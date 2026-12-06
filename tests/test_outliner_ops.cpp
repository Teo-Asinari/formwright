#include "dcc/gltf_io.hpp"
#include "dcc/outliner_ops.hpp"
#include "dcc/project.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

using dcc::PreviewNodeKind;
using dcc::PreviewObjectType;
using dcc::PreviewScene;

void require(bool ok, const std::string &what) {
    if (!ok) {
        std::cerr << "FAILED: " << what << '\n';
        std::exit(1);
    }
}

// C holds A and B; A holds A1; D stands alone.
PreviewScene tree() {
    PreviewScene s;
    const auto add = [&s](const char *name, int parent, bool collection) {
        s.objects.push_back({name, 0, 0, parent,
                             collection ? PreviewNodeKind::collection
                                        : PreviewNodeKind::object,
                             PreviewObjectType::empty, false, false});
        s.objects.back().sibling_order =
            static_cast<std::int32_t>(s.objects.size());
    };
    add("C", -1, true);  // 0
    add("A", 0, false);  // 1
    add("B", 0, false);  // 2
    add("A1", 1, false); // 3
    add("D", -1, false); // 4
    return s;
}

void names() {
    const std::vector<std::string> taken{"Cube", "Cube.001", "Cam.002"};
    require(dcc::outliner_unique_name("Light", taken) == "Light", "free name");
    require(dcc::outliner_unique_name("Cube", taken) == "Cube.002",
            "next free");
    require(dcc::outliner_unique_name("Cube.001", taken) == "Cube.002",
            "counts on from the stem");
    require(dcc::outliner_unique_name("Cam.002", taken) == "Cam.001",
            "the first free number");
    const std::vector<std::string> dotted{"v1.2"};
    require(dcc::outliner_unique_name("v1.2", dotted) == "v1.2.001",
            "a dot that is not a copy number stays");
}

void subtree_and_hierarchy() {
    const auto s = tree();
    const auto under = dcc::outliner_subtree(s, 0);
    require(under.size() == 4 && under.front() == 0,
            "subtree of the collection");
    require(dcc::outliner_subtree(s, 4) == std::vector<int>{4},
            "a leaf is alone");
    require(dcc::outliner_subtree(s, 9).empty(), "out of range");
    const auto all = dcc::outliner_hierarchy(s, {1});
    require(all == std::set<int>({1, 3}), "hierarchy adds the children");
}

void collection_transform_targets() {
    auto scene = tree();
    require(dcc::outliner_transform_targets(scene, {0}) ==
                std::vector<int>({1, 2}),
            "a collection transforms its roots, not carried children");
    require(dcc::outliner_transform_targets(scene, {0, 1, 3}) ==
                std::vector<int>({1, 2}),
            "collection plus explicit descendants does not double-transform");
    require(dcc::outliner_transform_targets(scene, {1, 3}) ==
                std::vector<int>({1}),
            "selected parents still carry selected children");
    require(dcc::outliner_transform_targets(scene, {4}) ==
                std::vector<int>({4}),
            "ordinary selection does not gather unrelated objects");
    scene.objects.push_back({"Nested", 0, 0, 0, PreviewNodeKind::collection,
                             PreviewObjectType::empty, false, false});
    scene.objects.push_back({"Nested member", 0, 0, 5, PreviewNodeKind::object,
                             PreviewObjectType::empty, false, false});
    scene.objects[4].collections.push_back(5);
    require(dcc::outliner_transform_targets(scene, {0}) ==
                std::vector<int>({1, 2, 4, 6}),
            "nested collections include linked members once");
    scene.objects[2].hide_select = true;
    std::vector<char> deleted(scene.objects.size());
    deleted[6] = 1;
    require(dcc::outliner_transform_targets(scene, {0}, deleted) ==
                std::vector<int>({1, 4}),
            "collection transforms skip locked and deleted objects");
    deleted[5] = 1;
    require(dcc::outliner_transform_targets(scene, {0}, deleted) ==
                std::vector<int>({1}),
            "a deleted collection does not contribute linked members");
    require(dcc::outliner_transform_targets(scene, {-1, 999}).empty(),
            "invalid selection is ignored");
    scene.objects[5].collections.push_back(0);
    scene.objects[0].collections.push_back(5);
    require(dcc::outliner_transform_targets(scene, {0}) ==
                std::vector<int>({1, 4, 6}),
            "collection-link cycles terminate without duplicate targets");
}

void isolate_toggles() {
    auto s = tree();
    dcc::outliner_isolate(s, 1, false, {});
    require(!s.objects[0].hide_viewport, "what holds it stays");
    require(!s.objects[1].hide_viewport && !s.objects[3].hide_viewport,
            "it and its children stay");
    require(s.objects[2].hide_viewport && s.objects[4].hide_viewport,
            "the rest hide");
    require(!s.objects[2].hide_render, "the other column is left alone");
    dcc::outliner_isolate(s, 1, false, {});
    for (const auto &node : s.objects)
        require(!node.hide_viewport, "isolating again shows everything");
    const std::vector<char> deleted{0, 0, 0, 0, 1};
    dcc::outliner_isolate(s, 1, true, deleted);
    require(!s.objects[4].hide_render, "a deleted row is left alone");
    require(s.objects[2].hide_render, "the render column");
}

std::array<float, 16> compose(const dcc::Transform &t, dcc::Vec3 p) {
    const float cx = std::cos(t.rotation.x), sx = std::sin(t.rotation.x);
    const float cy = std::cos(t.rotation.y), sy = std::sin(t.rotation.y);
    const float cz = std::cos(t.rotation.z), sz = std::sin(t.rotation.z);
    std::array<float, 16> m{};
    m[0] = cz * cy * t.scale.x;
    m[1] = sz * cy * t.scale.x;
    m[2] = -sy * t.scale.x;
    m[4] = (cz * sy * sx - sz * cx) * t.scale.y;
    m[5] = (sz * sy * sx + cz * cx) * t.scale.y;
    m[6] = cy * sx * t.scale.y;
    m[8] = (cz * sy * cx + sz * sx) * t.scale.z;
    m[9] = (sz * sy * cx - cz * sx) * t.scale.z;
    m[10] = cy * cx * t.scale.z;
    m[12] = p.x - (m[0] * p.x + m[4] * p.y + m[8] * p.z) + t.translation.x;
    m[13] = p.y - (m[1] * p.x + m[5] * p.y + m[9] * p.z) + t.translation.y;
    m[14] = p.z - (m[2] * p.x + m[6] * p.y + m[10] * p.z) + t.translation.z;
    m[15] = 1.F;
    return m;
}

void view_filters_and_sorts() {
    auto s = tree();
    s.objects[1].type = PreviewObjectType::mesh;  // A
    s.objects[2].type = PreviewObjectType::light; // B
    s.objects[3].type = PreviewObjectType::mesh;  // A1
    dcc::OutlinerViewOptions all;
    const auto plain = dcc::outliner_view(s, all);
    require(plain.children[1] == std::vector<int>{3},
            "children under parents");
    require(plain.depth[3] == 2, "at their depth");
    auto flat = all;
    flat.object_children = false;
    const auto beside = dcc::outliner_view(s, flat);
    require(beside.children[1].empty(), "no children under an object");
    require(beside.children[0] == std::vector<int>({1, 3, 2}),
            "they sit beside it, in order");
    require(beside.depth[3] == 1, "at its depth");
    auto no_meshes = all;
    no_meshes.meshes = false;
    const auto lights = dcc::outliner_view(s, no_meshes);
    require(lights.children[0] == std::vector<int>{2}, "meshes filtered out");
    no_meshes.others = false;
    no_meshes.lights = false;
    s.objects[3].type = PreviewObjectType::light;
    no_meshes.lights = true;
    const auto passed = dcc::outliner_view(s, no_meshes);
    require(passed.children[0] == std::vector<int>({3, 2}),
            "a filtered row passes up what it holds");
    auto sorted = all;
    sorted.sort_alphabetically = true;
    s.objects[4].name = "a-first";
    const auto named = dcc::outliner_view(s, sorted);
    require(named.roots == std::vector<int>({0, 4}), "collections stay first");
    s.objects[1].name = "zed";
    const auto named2 = dcc::outliner_view(s, sorted);
    require(named2.children[0] == std::vector<int>({2, 1}), "objects by name");
}

void flags_survive_a_project() {
    dcc::Project project;
    dcc::PreviewScene s = tree();
    s.objects[0].exclude = true;
    s.objects[1].hide_select = true;
    s.objects[2].holdout = true;
    s.objects[3].indirect_only = true;
    s.objects[1].flat_shading = true;
    s.objects[3].ray_visibility &= ~(dcc::kRayDiffuse | dcc::kRayShadow);
    s.objects[0].color_tag = 5;
    s.objects[4].collections = {0};
    s.objects[2].instance_of = 0;
    project.preview_scene = s;
    const auto path = std::filesystem::temp_directory_path() /
                      "formwright_outliner_flags.andcc";
    dcc::save_project_atomic(path, project);
    const auto loaded = dcc::load_project(path);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    require(loaded.project.preview_scene.has_value(), "the scene comes back");
    const auto &o = loaded.project.preview_scene->objects;
    require(o[0].exclude && !o[1].exclude, "exclude round trips");
    require(o[1].hide_select && !o[0].hide_select, "selectable round trips");
    require(o[2].holdout && !o[3].holdout, "holdout round trips");
    require(o[3].indirect_only && !o[2].indirect_only,
            "indirect only round trips");
    require(o[1].flat_shading && !o[0].flat_shading,
            "flat shading round trips");
    require(o[3].ray_visibility ==
                    (dcc::kRayAll & ~(dcc::kRayDiffuse | dcc::kRayShadow)) &&
                o[0].ray_visibility == dcc::kRayAll,
            "ray visibility round trips");
    require(o[0].color_tag == 5 && o[1].color_tag == 0,
            "colour tag round trips");
    require(o[4].collections == std::vector<std::int32_t>{0} &&
                o[0].collections.empty(),
            "links round trip");
    require(o[2].instance_of == 0 && o[1].instance_of == -1,
            "instances round trip");
}

void links_and_holders() {
    auto s = tree();
    s.objects.push_back({"E", 0, 0, -1, PreviewNodeKind::collection,
                         PreviewObjectType::empty, false, false}); // 5
    require(dcc::outliner_holders(s, 3) == std::vector<int>{0},
            "a grandchild's holder is the nearest collection");
    require(dcc::outliner_link(s, 3, 5), "an object links to a collection");
    require(!dcc::outliner_link(s, 3, 5), "not twice");
    require(!dcc::outliner_link(s, 3, 0), "not where it already is");
    require(!dcc::outliner_link(s, 3, 4), "only into a collection");
    require(dcc::outliner_holders(s, 3) == std::vector<int>({0, 5}),
            "two now");
    const auto view = dcc::outliner_view(s, {});
    require(view.children[5] == std::vector<int>{3}, "a row in each");
    require(!dcc::outliner_unlink(s, 3, 0),
            "under a parent it follows the parent there");
    require(dcc::outliner_unlink(s, 3, 5), "a link goes");
    require(s.objects[3].collections.empty(), "and is gone");
    s.objects[2].collections = {5};
    require(dcc::outliner_unlink(s, 2, 0), "a primary gives way");
    require(s.objects[2].parent == 5 && s.objects[2].collections.empty(),
            "to its first link");
    require(dcc::outliner_unlink(s, 2, 5) && s.objects[2].parent == -1,
            "the last leaves it in the Scene Collection");
}

void hidden_needs_every_route() {
    auto s = tree();
    s.objects.push_back({"E", 0, 0, -1, PreviewNodeKind::collection,
                         PreviewObjectType::empty, false, false}); // 5
    s.objects[2].collections = {5};
    s.objects[0].hide_viewport = true;
    require(!dcc::preview_object_hidden(s.objects, 2, false, {}),
            "shown through the other collection");
    require(dcc::preview_object_hidden(s.objects, 1, false, {}),
            "with one route, hidden with it");
    s.objects[5].exclude = true;
    require(dcc::preview_object_hidden(s.objects, 2, false, {}),
            "hidden once every route is");
    s.objects[0].hide_viewport = false;
    require(!dcc::preview_object_hidden(s.objects, 2, false, {}),
            "shown again");
    s.objects[2].hide_viewport = true;
    require(dcc::preview_object_hidden(s.objects, 2, false, {}),
            "its own flag still counts");
}

void instances_follow_matrices() {
    PreviewScene s;
    const auto add = [&s](const char *name, int parent, PreviewNodeKind kind,
                          PreviewObjectType type) {
        s.objects.push_back({name, 0, 1, parent, kind, type, false, false});
    };
    add("Source", -1, PreviewNodeKind::collection,
        PreviewObjectType::empty);                                    // 0
    add("Mesh", 0, PreviewNodeKind::object, PreviewObjectType::mesh); // 1
    add("A", -1, PreviewNodeKind::object, PreviewObjectType::empty);  // 2
    s.objects[2].instance_of = 0;
    s.objects[0].exclude = true; // the usual way to keep a source out of sight
    std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0,
                                   0, 0, 1, 0, 0, 0, 0, 1};
    auto moved = identity;
    moved[12] = 5.F;
    std::vector<std::array<float, 16>> models{identity, identity, moved};
    auto shown = dcc::outliner_instances(s, models, {});
    require(shown.size() == 1 && shown[0].mesh == 1,
            "an instance shows the mesh");
    require(shown[0].model[12] == 5.F, "at the Empty's matrix");
    const std::vector<std::uint8_t> skip{0, 0, 1};
    require(dcc::outliner_instances(s, models, skip).empty(),
            "a skipped Empty shows nothing");
    // A collection holding an instance of itself stops.
    s.objects[2].parent = 0;
    require(dcc::outliner_instances(s, models, {}).size() < 64,
            "a cycle stops");
    // Nested: B instances Outer, which holds A, which instances Source.
    s.objects[2].parent = -1;
    add("Outer", -1, PreviewNodeKind::collection,
        PreviewObjectType::empty); // 3
    s.objects[2].parent = 3;
    add("B", -1, PreviewNodeKind::object, PreviewObjectType::empty); // 4
    s.objects[4].instance_of = 3;
    auto far = identity;
    far[13] = 3.F;
    models = {identity, identity, moved, identity, far};
    shown = dcc::outliner_instances(s, models, {});
    bool nested = false;
    for (const auto &one : shown)
        nested = nested || (one.model[12] == 5.F && one.model[13] == 3.F);
    require(nested, "nested instances multiply");
}

void old_project_keeps_its_tree() {
    // Written by the format 32 code, before links, instances and these flags.
    const auto path = std::filesystem::path(FORMWRIGHT_TEST_DATA) / "projects" /
                      "v32_collection_tree.andcc";
    const auto loaded = dcc::load_project(path);
    require(loaded.project.preview_scene.has_value(), "the old scene loads");
    const auto &s = *loaded.project.preview_scene;
    require(s.objects.size() == 4, "four rows");
    require(s.objects[0].name == "Props" && s.objects[1].name == "Mesh" &&
                s.objects[2].name == "Child" && s.objects[3].name == "Sun",
            "the names");
    require(s.objects[0].parent == -1 && s.objects[1].parent == 0 &&
                s.objects[2].parent == 1 && s.objects[3].parent == -1,
            "the parents");
    require(s.objects[0].kind == PreviewNodeKind::collection, "the kinds");
    require(s.objects[1].hide_render && s.objects[2].hide_viewport,
            "the visibility");
    for (const auto &node : s.objects)
        require(node.collections.empty() && node.instance_of == -1 &&
                    !node.exclude && !node.holdout && node.color_tag == 0 &&
                    node.ray_visibility == dcc::kRayAll,
                "nothing new is made up");
    const auto view = dcc::outliner_view(s, {});
    require(view.roots == std::vector<int>({0, 3}), "the tree's roots");
    require(view.children[0] == std::vector<int>{1} &&
                view.children[1] == std::vector<int>{2},
            "and the tree under them");
}

void orphans_purge_and_restore() {
    PreviewScene s;
    s.textures.resize(4);
    for (auto &texture : s.textures) {
        texture.width = texture.height = 1;
        texture.rgba.assign(4, 200);
    }
    s.materials.resize(3);
    s.materials[0].name = "Used";
    s.materials[0].textures[0] = 0;
    s.materials[1].name = "Unused";
    s.materials[1].textures[0] = 1;
    s.materials[2].name = "Also unused";
    dcc::PreviewDraw d;
    d.material = 0;
    d.textures[1] = 2;
    s.draws.push_back(d);
    auto o = dcc::outliner_orphans(s);
    require(o.materials == std::vector<int>({1, 2}),
            "materials nothing draws");
    require(o.textures == std::vector<int>({1, 3}),
            "textures no draw or used material binds");
    require(dcc::outliner_orphans(s, {3}).textures == std::vector<int>{1},
            "and a graph's texture counts as used");
    auto purged = dcc::outliner_purge(s, o);
    require(s.materials.size() == 3 && s.materials[1].name.empty() &&
                s.materials[0].name == "Used",
            "a purge blanks them where they stand");
    require(s.textures[1].width == 0 && s.textures[1].rgba.empty() &&
                s.textures[0].width == 1,
            "textures too");
    require(dcc::outliner_orphans(s).materials.empty() &&
                dcc::outliner_orphans(s).textures.empty(),
            "and they are no longer listed");
    dcc::outliner_restore(s, std::move(purged));
    require(s.materials[1].name == "Unused" && s.textures[1].width == 1 &&
                s.textures[1].rgba.size() == 4,
            "restore puts them back");
}

void data_rows() {
    auto s = tree();
    s.objects[1].type = PreviewObjectType::mesh;
    s.objects[2].type = PreviewObjectType::light;
    s.materials.resize(1);
    s.materials[0].name = "M";
    const std::vector<char> deleted{0, 0, 0, 0, 1};
    using Mode = dcc::OutlinerDataMode;
    auto rows = dcc::outliner_data_rows(s, deleted, Mode::blender_file, {});
    require(rows.size() == 7, "a folder per kind of data, closed");
    const auto find = [](const auto &list, const std::string &key) {
        return std::find_if(list.begin(), list.end(),
                            [&](const auto &r) { return r.key == key; });
    };
    require(find(rows, "file/meshes")->detail == "1", "with a count");
    require(find(rows, "file/empties")->detail == "1",
            "of what is not deleted");
    rows = dcc::outliner_data_rows(s, deleted, Mode::blender_file,
                                   {"file/meshes", "file/materials"});
    const auto mesh = find(rows, "file/meshes/1");
    require(mesh != rows.end() && mesh->object == 1 && mesh->label == "A",
            "open, it lists the object");
    const auto mat = find(rows, "file/materials/0");
    require(mat != rows.end() && mat->material == 0, "and the material");
    rows = dcc::outliner_data_rows(s, deleted, Mode::scenes, {});
    require(rows.size() == 1 && rows[0].key == "scene", "the one scene");
    rows = dcc::outliner_data_rows(s, deleted, Mode::scenes, {"scene"});
    require(find(rows, "scene/world") != rows.end(), "with its world");
    rows = dcc::outliner_data_rows(s, deleted, Mode::orphans, {});
    require(rows.size() == 1 && rows[0].material == 0, "an unused material");
}

PreviewScene one_triangle_instanced() {
    PreviewScene s;
    s.vertices = {{{0.F, 0.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 0.F},
                  {{1.F, 0.F, 0.F}, {0.F, 0.F, 1.F}, 1.F, 0.F},
                  {{0.F, 1.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 1.F}};
    s.indices = {0, 1, 2};
    dcc::PreviewDraw d;
    d.index_count = 3;
    s.draws.push_back(d);
    s.objects.push_back({"Source", 0, 0, -1, PreviewNodeKind::collection,
                         PreviewObjectType::empty, false, false});
    s.objects.push_back({"Mesh", 0, 1, 0, PreviewNodeKind::object,
                         PreviewObjectType::mesh, false, false});
    s.objects.push_back({"Empty", 0, 0, -1, PreviewNodeKind::object,
                         PreviewObjectType::empty, false, false});
    s.objects[2].instance_of = 0;
    return s;
}

void instances_become_real() {
    auto s = one_triangle_instanced();
    s.objects[0].ray_visibility &= ~dcc::kRayGlossy;
    s.objects[2].ray_visibility &= ~dcc::kRayShadow;
    const std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0,
                                         0, 0, 1, 0, 0, 0, 0, 1};
    auto moved = identity;
    moved[12] = 5.F;
    std::vector<std::array<float, 16>> models{identity, identity, moved};
    dcc::outliner_realize_instances(s, models, {});
    require(s.objects.size() == 4 && models.size() == 4, "one object more");
    require(s.objects[3].name == "Mesh.001", "named apart");
    require(s.objects[3].draw_count == 1 && s.objects[3].first_draw == 1,
            "with a draw of its own");
    require(s.draws.size() == 2 && s.draws[1].first_index == 3,
            "over indices of its own");
    require(s.vertices.size() == 6 && s.indices[3] == 3, "and vertices");
    require(models[3][12] == 5.F, "at the Empty's matrix");
    require(s.objects[3].ray_visibility ==
                (dcc::kRayAll & ~dcc::kRayGlossy & ~dcc::kRayShadow),
            "realized mesh keeps source and instancer ray restrictions");
}

void instances_export_to_gltf() {
    auto s = one_triangle_instanced();
    s.objects.push_back({"Lamp", 0, 0, 0, PreviewNodeKind::object,
                         PreviewObjectType::light, false, false});
    s.lights.resize(1);
    s.lights[0].type = dcc::PreviewLightType::point;
    const std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0,
                                         0, 0, 1, 0, 0, 0, 0, 1};
    auto moved = identity;
    moved[12] = 5.F;
    dcc::GltfExportOptions options;
    options.object_models = {identity, identity, moved, identity};
    dcc::outliner_realize_instances(s, options.object_models, {});
    options.excluded.assign(s.objects.size(), 0);
    const auto path =
        std::filesystem::temp_directory_path() / "formwright_instances.gltf";
    dcc::export_gltf(path, s, options);
    const auto back = dcc::import_gltf(path);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    const auto named = [&back](const std::string &name) {
        return std::find_if(back.objects.begin(), back.objects.end(),
                            [&](const auto &o) { return o.name == name; });
    };
    require(named("Mesh.001") != back.objects.end(),
            "the instance's mesh is in the file");
    require(named("Lamp.001") != back.objects.end(), "and its light");
    require(back.lights.size() == 2, "two lights come back");
    // Importing frames the scene, so measure in the mesh's own widths.
    const auto span = [&back](const std::string &name) {
        const auto &node =
            *std::find_if(back.objects.begin(), back.objects.end(),
                          [&](const auto &o) { return o.name == name; });
        const auto &draw = back.draws[node.first_draw];
        std::pair<float, float> out{1e30F, -1e30F};
        for (std::uint32_t i = 0; i < draw.index_count; ++i) {
            const float x =
                back.vertices[back.indices[draw.first_index + i]].position.x;
            out = {std::min(out.first, x), std::max(out.second, x)};
        }
        return out;
    };
    const auto source = span("Mesh"), copy = span("Mesh.001");
    const float width = source.second - source.first;
    require(width > 0.F &&
                std::abs((copy.first - source.first) / width - 5.F) < 0.01F,
            "at the Empty's matrix");
}

void picking_time() {
    // What a click costs on a heavy mesh: a grid of two million triangles.
    PreviewScene s;
    const std::uint32_t side = 1001;
    s.vertices.reserve(side * side);
    for (std::uint32_t y = 0; y < side; ++y)
        for (std::uint32_t x = 0; x < side; ++x)
            s.vertices.push_back(
                {{static_cast<float>(x), static_cast<float>(y), 0.F},
                 {0.F, 0.F, 1.F},
                 0.F,
                 0.F});
    s.indices.reserve((side - 1) * (side - 1) * 6);
    for (std::uint32_t y = 0; y + 1 < side; ++y)
        for (std::uint32_t x = 0; x + 1 < side; ++x) {
            const auto a = y * side + x;
            for (const auto i :
                 {a, a + 1, a + side, a + 1, a + side + 1, a + side})
                s.indices.push_back(i);
        }
    dcc::PreviewDraw d;
    d.index_count = static_cast<std::uint32_t>(s.indices.size());
    s.draws.push_back(d);
    s.objects.push_back({"Grid", 0, 1, -1, PreviewNodeKind::object,
                         PreviewObjectType::mesh, false, false});
    const auto start = std::chrono::steady_clock::now();
    const auto hit =
        dcc::outliner_pick(s, {}, {500.2F, 500.2F, 5.F}, {0.F, 0.F, -1.F}, {});
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    std::cout << "pick over 2M triangles: " << ms << " ms\n";
    require(hit == 0, "it hits the grid");
}

void picking() {
    auto s = one_triangle_instanced();
    s.objects[2].instance_of = -1;
    const std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0,
                                         0, 0, 1, 0, 0, 0, 0, 1};
    auto moved = identity;
    moved[12] = 5.F;
    const std::vector<std::array<float, 16>> at{identity, moved, identity};
    const dcc::Vec3 down{0.F, 0.F, -1.F};
    require(dcc::outliner_pick(s, at, {5.2F, 0.2F, 3.F}, down, {}) == 1,
            "a ray finds the mesh where its matrix puts it");
    require(dcc::outliner_pick(s, at, {0.2F, 0.2F, 3.F}, down, {}) == -1,
            "and not where it is unmoved");
    const std::vector<std::uint8_t> skip{0, 1, 0};
    require(dcc::outliner_pick(s, at, {5.2F, 0.2F, 3.F}, down, skip) == -1,
            "a skipped mesh is looked through");
    require(dcc::outliner_pick(s, at, {5.2F, 0.2F, -3.F}, down, {}) == -1,
            "nothing behind the ray");
}

void inherited_flags() {
    auto s = tree();
    s.objects[0].holdout = true;
    require(dcc::outliner_inherits(s, 3, &dcc::PreviewObject::holdout),
            "a flag reaches what is under it");
    require(!dcc::outliner_inherits(s, 4, &dcc::PreviewObject::holdout),
            "and not what is not");
}

void decompose_round_trips() {
    const dcc::Vec3 pivot{1.F, -2.F, 0.5F};
    const std::vector<dcc::Transform> cases{
        {},
        {{1.F, 2.F, 3.F}, {0.3F, -0.7F, 1.1F}, {2.F, 0.5F, 3.F}},
        {{-4.F, 0.F, 1.F}, {0.F, 1.5707963F, 0.F}, {1.F, 1.F, 1.F}},
        {{0.F, 0.F, 0.F}, {0.2F, 0.1F, 0.F}, {-2.F, 1.F, 1.F}},
    };
    for (const auto &t : cases) {
        const auto m = compose(t, pivot);
        const auto back = dcc::outliner_decompose(m, pivot);
        require(back.has_value(), "a plain transform decomposes");
        const auto again = compose(*back, pivot);
        for (std::size_t i = 0; i < 16; ++i)
            require(std::abs(m[i] - again[i]) < 1e-3F,
                    "the same matrix comes back");
        const dcc::Vec3 changed_pivot{17.F, -30.F, 12.F};
        const auto held = dcc::outliner_rebase_pivot(t, m, changed_pivot);
        require(held.rotation == t.rotation && held.scale == t.scale,
                "sculpt pivot rebase keeps exact rotation and scale");
        const auto moved = compose(held, changed_pivot);
        for (std::size_t i = 0; i < 16; ++i)
            require(std::abs(m[i] - moved[i]) < 1e-4F,
                    "changed bounds pivot must not move the object");
    }
    // A sheared matrix has no Transform.
    auto sheared = compose({}, {});
    sheared[4] = 0.5F;
    require(!dcc::outliner_decompose(sheared, {}).has_value(),
            "shear refused");
    std::array<float, 16> flat{};
    flat[15] = 1.F;
    require(!dcc::outliner_decompose(flat, {}).has_value(),
            "zero scale refused");
}

} // namespace

int main() try {
    names();
    subtree_and_hierarchy();
    collection_transform_targets();
    isolate_toggles();
    view_filters_and_sorts();
    inherited_flags();
    flags_survive_a_project();
    links_and_holders();
    hidden_needs_every_route();
    instances_follow_matrices();
    old_project_keeps_its_tree();
    orphans_purge_and_restore();
    instances_become_real();
    picking();
    picking_time();
    instances_export_to_gltf();
    data_rows();
    decompose_round_trips();
    std::cout << "outliner ops tests passed\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << "FAILED: " << error.what() << '\n';
    return 1;
}
