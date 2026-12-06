#include "dcc/preview_io.hpp"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace dcc;
void require(bool value, const char *message) {
    if (!value) {
        std::cerr << "FAILED: " << message << '\n';
        throw std::runtime_error(message);
    }
}

void compaction_preserves_referenced_geometry() {
    auto scene = make_cube_preview();
    const auto cube = scene;
    const auto vertex_base = static_cast<std::uint32_t>(scene.vertices.size());
    scene.vertices.insert(scene.vertices.end(), cube.vertices.begin(),
                          cube.vertices.end());
    scene.vertices.resize(scene.vertices.size() + 100); // abandoned edit data
    auto active = cube.draws[0];
    active.first_index = static_cast<std::uint32_t>(scene.indices.size());
    for (auto raw : cube.indices)
        scene.indices.push_back(vertex_base + raw);
    active.face_sets.assign(active.index_count / 3, 7);
    active.hidden.assign(active.index_count / 3, 1);
    active.hand.assign(active.index_count / 3, 1);
    active.bsdf.transmission = .3F;
    active.material = 0;
    scene.materials.push_back(material_from_draw(active, "Retained material"));
    scene.draws.push_back(active);
    scene.objects[0].first_draw = 1;
    scene.objects[0].rest[12] = 3.F;
    auto linked = scene.objects[0];
    linked.name = "Hidden linked mesh";
    linked.hide_viewport = true;
    linked.hide_render = true;
    linked.parent = 0;
    scene.objects.push_back(linked);
    // Unowned draws are obsolete storage, not another object to export.
    auto abandoned = active;
    abandoned.first_index = 0xFFFFFFFFU;
    scene.draws.push_back(abandoned);
    // Voxel paint, a distinct value per vertex, follows its vertex.
    scene.vertex_materials.resize(scene.vertices.size());
    for (std::size_t i = 0; i < scene.vertex_materials.size(); ++i) {
        scene.vertex_materials[i][0] = static_cast<std::uint8_t>(i * 7 + 1);
        scene.vertex_materials[i][kVertexPaintWeight] = 255;
    }
    const auto original_size = scene.vertices.size();
    auto source = scene;
    compact_preview_geometry(scene);
    require(has_vertex_materials(scene), "voxel paint was dropped");
    for (std::size_t i = 0; i < scene.indices.size(); ++i)
        require(scene.vertex_materials[scene.indices[i]] ==
                    source.vertex_materials
                        [source.indices[source.draws[1].first_index + i]],
                "voxel paint did not follow its vertex");
    auto grown = source;
    grown.vertices.push_back({});
    fit_vertex_materials(grown);
    require(grown.vertex_materials.size() == grown.vertices.size() &&
                grown.vertex_materials.back()[kVertexPaintWeight] == 0,
            "a new vertex carries no paint");
    require(source.vertices.size() == original_size,
            "source scene was changed");
    require(scene.draws.size() == 1 &&
                scene.indices.size() == cube.indices.size(),
            "obsolete draws/indices survived compaction");
    require(scene.vertices.size() == cube.vertices.size(),
            "corners were welded or unused vertices retained");
    for (std::size_t i = 0; i < scene.indices.size(); ++i)
        require(scene.vertices[scene.indices[i]] ==
                    cube.vertices[cube.indices[i]],
                "position, normal or UV changed during compaction");
    require(scene.objects.size() == 2 && scene.objects[0].first_draw == 0 &&
                scene.objects[1].first_draw == 0 &&
                scene.objects[1].draw_count == 1 &&
                scene.objects[1].hide_viewport &&
                scene.objects[1].hide_render && scene.objects[1].parent == 0 &&
                scene.objects[0].rest[12] == 3.F,
            "linked/hidden objects or hierarchy changed");
    require(scene.draws[0].face_sets == active.face_sets &&
                scene.draws[0].hidden == active.hidden &&
                scene.draws[0].hand == active.hand &&
                scene.draws[0].bsdf.transmission == .3F &&
                scene.draws[0].material == 0 && scene.materials.size() == 1,
            "draw/material/face metadata was lost");
    const auto hash = preview_scene_hash(scene);
    compact_preview_geometry(scene);
    require(preview_scene_hash(scene) == hash,
            "compaction was not idempotent");
    auto standalone = cube;
    standalone.objects.clear();
    standalone.vertices.resize(standalone.vertices.size() + 10);
    compact_preview_geometry(standalone);
    require(standalone.draws.size() == 1 &&
                standalone.vertices.size() == cube.vertices.size(),
            "legacy objectless geometry was discarded");
    auto invalid = cube;
    invalid.indices[0] = static_cast<std::uint32_t>(invalid.vertices.size());
    const auto invalid_hash = preview_scene_hash(invalid);
    bool failed = false;
    try {
        compact_preview_geometry(invalid);
    } catch (const std::runtime_error &) {
        failed = true;
    }
    require(failed && preview_scene_hash(invalid) == invalid_hash,
            "invalid reference was accepted or mutated before rejection");
}

// The data an interchange round trip needs survives an .andmesh save and
// load, and framing stays invertible: a vertex framed into the unit volume
// comes back out in the source file's units as p * unit_scale + unit_origin,
// and the rest matrices move with it.
void round_trip_data_survives_save_and_framing(
    const std::filesystem::path &path) {
    auto scene = make_cube_preview();
    scene.objects[0].rest[12] = 5.F; // translated by x = 5 before framing
    scene.cameras.push_back(PreviewCamera{});
    scene.cameras.back().orthographic = true;
    scene.cameras.back().orthographic_aspect = 1.5F;
    scene.textures.push_back({2, 2, std::vector<std::uint8_t>(16, 255)});
    scene.textures.back().sampler = {33071, 33648, 9728, 9987};
    const auto original = scene.vertices[0].position;
    frame_preview_scene(scene);
    const auto &framed = scene.vertices[0].position;
    const Vec3 back{framed.x * scene.unit_scale + scene.unit_origin.x,
                    framed.y * scene.unit_scale + scene.unit_origin.y,
                    framed.z * scene.unit_scale + scene.unit_origin.z};
    require(std::abs(back.x - original.x) < 1.0e-5F &&
                std::abs(back.y - original.y) < 1.0e-5F &&
                std::abs(back.z - original.z) < 1.0e-5F,
            "framing is not undone by the recorded units");
    require(std::abs(scene.objects[0].rest[12] * scene.unit_scale +
                     scene.unit_origin.x - 5.F) < 1.0e-5F,
            "framing did not carry the rest translation");
    require(std::abs(scene.objects[0].rest[0] * scene.unit_scale - 1.F) <
                1.0e-5F,
            "framing did not scale the rest matrix");
    // A second framing composes with the first rather than replacing it.
    frame_preview_scene(scene);
    const auto &twice = scene.vertices[0].position;
    require(std::abs(twice.x * scene.unit_scale + scene.unit_origin.x -
                     original.x) < 1.0e-4F,
            "a second framing lost the first one's units");

    save_preview_scene(path, scene);
    const auto loaded = load_preview_scene(path);
    require(loaded.objects[0].rest == scene.objects[0].rest,
            "rest matrix was not saved");
    require(loaded.unit_scale == scene.unit_scale &&
                loaded.unit_origin == scene.unit_origin,
            "import units were not saved");
    require(loaded.cameras.back().orthographic_aspect == 1.5F,
            "orthographic aspect was not saved");
    require(loaded.textures.back().sampler == scene.textures.back().sampler,
            "texture sampler was not saved");

    auto bad = loaded;
    bad.objects[0].rest[15] = 2.F;
    bool rejected = false;
    try {
        validate_round_trip_data(bad);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "a non-affine rest matrix was accepted");
    bad = loaded;
    bad.textures.back().sampler.wrap_s = 1;
    rejected = false;
    try {
        validate_round_trip_data(bad);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "an undefined wrap mode was accepted");
}

// Blender's material datablocks: names numbered from their stem, a shared
// material's values reaching every user, maps only on assignment.
void material_datablocks() {
    PreviewScene scene;
    scene.draws.resize(3);
    scene.draws[0].roughness = 0.2F;
    scene.draws[1].roughness = 0.9F;
    require(unique_material_name(scene, "Glass") == "Glass", "a free name");
    const auto glass = make_draw_material(scene, 0, "Glass");
    require(glass == 0 && scene.materials[0].name == "Glass" &&
                scene.materials[0].roughness == 0.2F &&
                scene.draws[0].material == 0,
            "New takes the draw's values and links it");
    require(unique_material_name(scene, "Glass") == "Glass.001" &&
                unique_material_name(scene, "Glass.001") == "Glass.001",
            "taken names are numbered from their stem");
    scene.materials[0].textures[0] = 0;
    assign_material(scene, 1, glass);
    require(scene.draws[1].roughness == 0.2F &&
                scene.draws[1].textures[0] == 0,
            "assigning brings the material's values and maps");
    require(material_users(scene, glass) == 2, "two users");
    scene.materials[0].roughness = 0.6F;
    scene.materials[0].bsdf.transmission = 1.F;
    scene.draws[1].textures[0] = -1; // painted over, say
    apply_material(scene, 0);
    require(scene.draws[0].roughness == 0.6F &&
                scene.draws[1].bsdf.transmission == 1.F &&
                scene.draws[1].textures[0] == -1 &&
                scene.draws[2].roughness == 0.5F,
            "an edit reaches every user, and only them, without their maps");
    const auto single = make_draw_material(scene, 1, scene.materials[0].name);
    require(scene.materials[static_cast<std::size_t>(single)].name ==
                    "Glass.001" &&
                material_users(scene, glass) == 1 &&
                scene.draws[1].roughness == 0.6F,
            "Make Single User copies the material under a new name");
    assign_material(scene, 0, -1);
    require(scene.draws[0].material == -1 && scene.draws[0].roughness == 0.6F,
            "unlinking keeps the values");
    bool threw = false;
    try {
        assign_material(scene, 0, 7);
    } catch (const std::out_of_range &) {
        threw = true;
    }
    require(threw, "a missing material is refused");
}

int main() {
    material_datablocks();
    std::vector<PreviewObject> rows(4);
    rows[1].type = PreviewObjectType::light;
    rows[2].type = PreviewObjectType::camera;
    rows[3].type = PreviewObjectType::light;
    require(preview_component_index(rows, 1, PreviewObjectType::light) == 0,
            "first light index");
    require(preview_component_index(rows, 3, PreviewObjectType::light) == 1,
            "second light index");
    require(preview_component_index(rows, 2, PreviewObjectType::camera) == 0,
            "camera index");
    require(preview_component_index(rows, 0, PreviewObjectType::light) == -1,
            "a mesh is not a light");
    require(std::abs(degrees_from_cosine(1.F)) < 1.0e-3F,
            "cosine 1 is 0 degrees");
    require(std::abs(cosine_from_degrees(0.F) - 1.F) < 1.0e-4F,
            "0 degrees is cosine 1");
    require(std::abs(degrees_from_cosine(cosine_from_degrees(45.F)) - 45.F) <
                0.02F,
            "degree conversion round trip");

    PreviewScene scene;
    scene.vertices = {
        {{0, 0, 0}, {0, 0, 1}, 0, 0},
        {{1, 0, 0}, {0, 0, 1}, 1, 0},
        {{0, 1, 0}, {0, 0, 1}, 0, 1},
    };
    scene.indices = {0, 1, 2};
    scene.textures.push_back(PreviewTexture{1, 1, {255, 32, 16, 255}});
    scene.draws.push_back(
        PreviewDraw{0, 3, {0.2F, 0.3F, 0.4F}, 0.6F, 0.1F, 0});
    scene.lights.push_back(PreviewLight{PreviewLightType::spot,
                                        {1.F, 0.7F, 0.4F},
                                        12.F,
                                        {0.F, 2.F, 3.F},
                                        {0.F, -1.F, 0.F},
                                        0.9F,
                                        0.7F});
    scene.ambient = {0.01F, 0.02F, 0.03F};

    const auto path = std::filesystem::temp_directory_path() /
                      "formwright_preview_io_test.andmesh";
    std::filesystem::remove(path);
    save_preview_scene(path, scene);
    auto loaded = load_preview_scene(path);
    require(loaded.vertices.size() == 3 && loaded.indices == scene.indices,
            "geometry round trip failed");
    require(loaded.vertices[1].u == 1.F &&
                loaded.draws[0].albedo_texture() == 0,
            "uv/material lost");
    require(loaded.textures.size() == 1 && loaded.textures[0].rgba[0] == 255,
            "texture lost");
    require(loaded.lights[0].type == PreviewLightType::spot &&
                loaded.lights[0].intensity == 12.F,
            "light lost");
    require(loaded.ambient.y == 0.02F, "ambient lost");
    require(loaded.draws[0].face_sets.empty() &&
                loaded.draws[0].hidden.empty(),
            "a draw without regions gained some");

    // A sculpt's face sets and hidden triangles ride along with the draw;
    // ones that do not match its triangles are refused.
    {
        auto regions = scene;
        regions.draws[0].face_sets = {7};
        regions.draws[0].hidden = {1};
        save_preview_scene(path, regions);
        const auto back = load_preview_scene(path);
        require(back.draws[0].face_sets == regions.draws[0].face_sets &&
                    back.draws[0].hidden == regions.draws[0].hidden,
                "draw regions lost");
        regions.draws[0].face_sets = {7, 8};
        bool refused = false;
        try {
            save_preview_scene(path, regions);
        } catch (const std::runtime_error &) {
            refused = true;
        }
        require(refused, "mismatched draw regions were written");
        save_preview_scene(path, scene);
    }
    require(loaded.objects.size() == 1 &&
                loaded.objects[0].name == "Preview" &&
                loaded.objects[0].draw_count == 1,
            "object table missing");
    scene.objects.push_back({"Hero", 0, 1});
    save_preview_scene(path, scene);
    loaded = load_preview_scene(path);
    require(loaded.objects.size() == 1 && loaded.objects[0].name == "Hero",
            "named object lost");
    scene.draws.push_back(
        PreviewDraw{0, 3, {0.9F, 0.1F, 0.1F}, 0.4F, 0.F, -1});
    scene.objects = {{"Hero", 0, 1}, {"Sidekick", 1, 1}};
    save_preview_scene(path, scene);
    loaded = load_preview_scene(path);
    require(loaded.objects.size() == 2 &&
                loaded.objects[1].name == "Sidekick" &&
                loaded.objects[1].first_draw == 1,
            "second named object lost");
    scene.objects = {
        {"Folder", 0, 0, -1, PreviewNodeKind::collection},
        {"Hero", 0, 1, 0, PreviewNodeKind::object},
        {"Sidekick", 1, 1, 0, PreviewNodeKind::object},
        {"Camera", 0, 0, -1, PreviewNodeKind::object,
         PreviewObjectType::camera},
    };
    scene.objects[1].persistent_id = 101;
    scene.objects[2].persistent_id = 102;
    scene.cameras.push_back({true, 0.7F, 4.F, 0.1F, 250.F});
    scene.cameras.back().position = {3.F, 4.F, 5.F};
    scene.cameras.back().direction = {0.F, -1.F, 0.F};
    save_preview_scene(path, scene);
    loaded = load_preview_scene(path);
    require(loaded.objects.size() == 4 &&
                loaded.objects[0].kind == PreviewNodeKind::collection &&
                loaded.objects[1].parent == 0 && loaded.objects[2].parent == 0,
            "collection hierarchy lost");
    require(loaded.objects[1].persistent_id == 101 &&
                loaded.objects[2].persistent_id == 102,
            "persistent object IDs lost");
    require(dcc::preview_move_sibling(scene, 2, -1), "sibling move failed");
    require(dcc::preview_reparent(scene, 2, -1), "unparent to root failed");
    require(scene.objects[2].parent == -1, "unparent did not clear parent");
    require(dcc::preview_reparent(scene, 2, 0),
            "reparent into collection failed");
    require(scene.objects[2].parent == 0,
            "reparent lost collection membership");
    scene.objects[1].sibling_order = 20;
    scene.objects[2].sibling_order = 10;
    save_preview_scene(path, scene);
    loaded = load_preview_scene(path);
    require(loaded.objects[1].sibling_order == 20 &&
                loaded.objects[2].sibling_order == 10,
            "sibling order lost");
    const auto tree = preview_outliner(loaded);
    require(tree.children[0].size() == 2 && tree.children[0][0] == 2 &&
                tree.children[0][1] == 1,
            "outliner order did not follow sibling_order");
    {
        auto placed = loaded;
        require(dcc::preview_place(placed, 1, 0, 2) &&
                    dcc::preview_outliner(placed).children[0] ==
                        std::vector<int>{1, 2},
                "placing before a sibling did not reorder");
        require(dcc::preview_place(placed, 1, 0, -1) &&
                    dcc::preview_outliner(placed).children[0] ==
                        std::vector<int>{2, 1},
                "placing with no sibling did not go last");
        require(dcc::preview_place(placed, 2, -1, 0) &&
                    placed.objects[2].parent == -1 &&
                    dcc::preview_outliner(placed).roots.front() == 2,
                "placing did not move between parents");
        require(!dcc::preview_place(placed, 0, 1, -1),
                "placing a collection inside its own child was allowed");
    }
    require(loaded.cameras.size() == 1 && loaded.cameras[0].orthographic &&
                loaded.cameras[0].orthographic_scale == 4.F &&
                loaded.cameras[0].position == dcc::Vec3{3.F, 4.F, 5.F} &&
                loaded.cameras[0].direction == dcc::Vec3{0.F, -1.F, 0.F} &&
                loaded.objects[3].type == PreviewObjectType::camera,
            "camera lost");

    const auto before = loaded.lights[0].position;
    const auto before_intensity = loaded.lights[0].intensity;
    loaded.seams.push_back(
        {loaded.vertices[0].position, loaded.vertices[1].position});
    frame_preview_scene(loaded);
    require(loaded.seams.back().p0 == loaded.vertices[0].position &&
                loaded.seams.back().p1 == loaded.vertices[1].position,
            "framing detached seam marks");
    require(loaded.lights[0].position.y != before.y,
            "framing did not move lights");
    require(loaded.lights[0].intensity != before_intensity,
            "spot intensity was not scaled with framing");

    PreviewScene bad = scene;
    bad.draws[0].textures[0] = 9;
    bool rejected = false;
    try {
        save_preview_scene(path, bad);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "out-of-range texture index accepted");

    const auto cube = make_cube_preview();
    require(!cube.vertices.empty() && cube.draws.size() == 1 &&
                !cube.lights.empty(),
            "cube preview missing");
    require(cube.draws[0].roughness == kStartingRoughness,
            "the starting cube should be matte, not glossy");
    require(cube.draws[0].textures[1] < 0,
            "an unused roughness slot must not point at texture 0");
    require(cube.lights[0].position == Vec3{3.F, 4.F, 3.F},
            "the default key-light gizmo should sit outside the cube");
    require(cube.lights[0].position.x * cube.lights[0].direction.x +
                    cube.lights[0].position.y * cube.lights[0].direction.y +
                    cube.lights[0].position.z * cube.lights[0].direction.z <
                0.F,
            "the default key light should point back toward the cube");
    const auto cube_hash = preview_scene_hash(cube);
    require(cube_hash == preview_scene_hash(cube),
            "preview hash is not deterministic");
    const auto texture_hash = preview_texture_hash(scene);
    auto changed_cube = cube;
    changed_cube.ambient.x += 0.01F;
    require(cube_hash != preview_scene_hash(changed_cube),
            "preview render dependencies are not hashed");
    auto changed_textures = scene;
    changed_textures.textures[0].rgba[0] ^= 1U;
    require(texture_hash != preview_texture_hash(changed_textures),
            "preview texture replacement is not revisioned");
    // The scene's hash is its textures' own, combined in order; a texture's
    // own hash moves only with that texture.
    {
        std::vector<std::uint64_t> each;
        for (const auto &t : scene.textures)
            each.push_back(preview_texture_hash(t));
        require(combine_texture_hashes(each) == texture_hash,
                "the scene's texture hash combines its textures' own");
        require(preview_texture_hash(changed_textures.textures.front()) !=
                    each.front(),
                "a changed texture changes its own hash");
    }

    compaction_preserves_referenced_geometry();
    round_trip_data_survives_save_and_framing(path);
    std::filesystem::remove(path);
    std::cout << "preview io tests passed\n";
}
