#include "dcc/obj_io.hpp"
#include "dcc/scene_load.hpp"
#include "scratch_path.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace dcc;
// Printed before throwing: MSVC terminates on an uncaught exception without
// showing its message, so a Windows failure was otherwise just 0xc0000409.
void require(bool value, const char *message) {
    if (!value) {
        std::cerr << "FAILED: " << message << '\n';
        throw std::runtime_error(message);
    }
}
template <class Function>
void rejects(Function function, const char *message) {
    try {
        function();
    } catch (const std::runtime_error &) {
        return;
    }
    throw std::runtime_error(message);
}
bool near(float a, float b) { return std::abs(a - b) < 1e-4F; }

namespace {

// 2x2 RGBA PNG, top row (10,20,30) (40,50,60), bottom row (70,80,90)
// (100,110,120). The rows differ so the top-left to bottom-left origin flip is
// observable.
constexpr const char *kPngA =
    "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAYAAABytg0kAAAAGklEQVR42mPgEpH7r2Fk85/"
    "BLSDqf0pexX8AMtoHCQBDMTYAAAAASUVORK5CYII=";
// 1x1 RGBA PNG, (200,201,202).
constexpr const char *kPngB =
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mM4cfLUfwAIEwNbV"
    "be88QAAAABJRU5ErkJggg==";

std::vector<unsigned char> from_base64(std::string_view text) {
    static constexpr std::string_view kAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<unsigned char> out;
    unsigned bits = 0;
    int held = 0;
    for (const char c : text) {
        if (c == '=')
            break;
        const auto index = kAlphabet.find(c);
        if (index == std::string_view::npos)
            continue;
        bits = (bits << 6) | static_cast<unsigned>(index);
        held += 6;
        if (held >= 8) {
            held -= 8;
            out.push_back(static_cast<unsigned char>((bits >> held) & 0xFFU));
        }
    }
    return out;
}

void write_file(const std::filesystem::path &path, std::string_view text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    require(static_cast<bool>(out), "could not write fixture");
}

void write_png(const std::filesystem::path &path, const char *base64) {
    const auto bytes = from_base64(base64);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    require(static_cast<bool>(out), "could not write PNG fixture");
}

const PreviewVertex &corner(const PreviewScene &scene, std::size_t index) {
    return scene.vertices[scene.indices[index]];
}

// Every entry a draw names must be inside the scene it belongs to; a bad range
// is the kind of thing that only shows up as a GPU crash later.
void check_ranges(const PreviewScene &scene) {
    for (const auto &draw : scene.draws) {
        require(draw.index_count % 3 == 0, "draw is not triangulated");
        require(static_cast<std::size_t>(draw.first_index) +
                        draw.index_count <=
                    scene.indices.size(),
                "draw range escapes the index buffer");
    }
    for (const auto index : scene.indices)
        require(index < scene.vertices.size(),
                "index escapes the vertex buffer");
    for (const auto &draw : scene.draws)
        for (const auto texture : draw.textures)
            require(texture < static_cast<std::int32_t>(scene.textures.size()),
                    "texture index escapes the scene");
    std::size_t counted = 0;
    for (const auto &object : scene.objects)
        counted += object.draw_count;
    require(counted == scene.draws.size(),
            "objects do not partition the draws");
}

void transactional_reader_is_unchanged() {
    constexpr std::string_view quad =
        "# square\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nf 1 2 3 4\n";
    History history;
    const auto id = history.scene().allocate_id<MeshId>();
    auto transaction = import_obj(quad, id, "Square");
    require(!history.commit(transaction), "transactional OBJ import failed");
    const auto &mesh = history.scene().meshes().at(id);
    require(mesh.vertices.size() == 6 && mesh.indices.size() == 6,
            "quad was not triangulated");
    const auto roundtrip =
        import_obj(export_obj(mesh), MeshId{99}, "Roundtrip");
    Scene scene;
    require(!scene.apply(roundtrip), "exported OBJ did not import");
    require(scene.meshes().at(MeshId{99}).indices.size() == 6,
            "roundtrip topology differs");
    require(!history.undo() && history.scene().meshes().empty(),
            "import was not undoable");

    const auto before = history.scene().canonical_state();
    rejects(
        [&] { (void)import_obj("v 0 0 nope\nf 1 1 1\n", MeshId{2}, "Bad"); },
        "malformed float accepted");
    require(history.scene().canonical_state() == before,
            "failed parse mutated scene");
    rejects(
        [&] {
            (void)import_obj("v 0 0 0\nv 1 0 0\nf 1 2 9\n", MeshId{2}, "Bad");
        },
        "bad index accepted");
    rejects(
        [&] {
            (void)import_obj("v 0 0 0\nv 1 0 0\nv 2 0 0\nf 1 2 3\n", MeshId{2},
                             "Bad");
        },
        "degenerate face accepted");
    ObjLimits tiny;
    tiny.max_bytes = 4;
    rejects([&] { (void)import_obj(quad, MeshId{2}, "Large", tiny); },
            "byte limit ignored");
    ObjLimits one;
    one.max_triangles = 1;
    rejects([&] { (void)import_obj(quad, MeshId{2}, "Large", one); },
            "triangle limit ignored");
    Mesh invalid{MeshId{8}, "Invalid", {}, {0}};
    rejects([&] { (void)export_obj(invalid); },
            "invalid mesh export accepted");
    constexpr std::string_view negative =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nf -3 -2 -1\n";
    require(import_obj(negative, MeshId{3}, "Negative").commands.size() == 1,
            "negative indices rejected");

    const auto path = dcc::test::scratch_path("formwright_obj_io_test", ".obj");
    export_obj_file(scene.meshes().at(MeshId{99}), path);
    require(import_obj_file(path, MeshId{100}, "File").commands.size() == 1,
            "file import failed");
    std::filesystem::remove(path);
}

void uvs_and_index_forms() {
    // Two triangles sharing an edge in space but not in UV space: positions 2
    // and 3 appear under two different vt, which is exactly how OBJ writes a
    // seam.
    constexpr std::string_view source =
        "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
        "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvt 0.25 0.5\nvt 0.75 0.5\n"
        "vn 0 0 1\n"
        "f 1/1/1 2/2/1 3/3/1\n"
        "f 1/1/1 3/5/1 4/6/1\n";
    ObjImportReport report;
    const auto scene =
        import_obj_preview_source(source, {}, "Seam", {}, &report);
    check_ranges(scene);
    require(report.texcoords == 6 && report.normals == 1,
            "vt/vn records were not read");
    require(scene.indices.size() == 6, "two triangles did not survive");
    // 4 positions, but position 3 carries two UVs and so must split in two.
    require(scene.vertices.size() == 5,
            "the UV seam was collapsed onto one vertex");
    require(near(corner(scene, 2).u, 1.0F) && near(corner(scene, 2).v, 1.0F),
            "UV was not carried");
    require(near(corner(scene, 4).u, 0.25F) && near(corner(scene, 4).v, 0.5F),
            "seam UV was not carried");
    require(near(corner(scene, 0).normal.z, 1.0F), "vn was not carried");
    require(scene.draws.size() == 1 && scene.objects.size() == 1,
            "an untextured OBJ is one draw");

    // v//vn, v/vt, bare v and negative indices in every slot all resolve.
    constexpr std::string_view forms =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0.5 0.25\nvn 0 1 0\n"
        "f 1//1 2//1 3//1\n"
        "f -3/-1 -2/-1 -1/-1\n"
        "f 1 2 3\n";
    const auto mixed = import_obj_preview_source(forms, {}, "Forms");
    check_ranges(mixed);
    require(mixed.indices.size() == 9, "an index form was dropped");
    require(near(corner(mixed, 0).normal.y, 1.0F), "v//vn lost its normal");
    require(near(corner(mixed, 0).u, 0.0F), "v//vn invented a UV");
    require(near(corner(mixed, 3).u, 0.5F) && near(corner(mixed, 3).v, 0.25F),
            "negative vt did not resolve");
    // The bare-v face gives no normal, so one is generated from the face
    // itself.
    require(near(std::abs(corner(mixed, 6).normal.z), 1.0F),
            "a missing normal was not generated");
    // Three corner spellings over three positions: nine distinct triples.
    require(mixed.vertices.size() == 9,
            "distinct (v,vt,vn) triples were merged");
}

void materials_and_textures() {
    const auto dir =
        std::filesystem::temp_directory_path() /
        ("formwright_obj_mtl_test." + std::to_string(FORMWRIGHT_TEST_PID));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    write_png(dir / "albedo.png", kPngA);
    write_png(dir / "rough.png", kPngB);
    write_file(dir / "cube.mtl", "# fixture\n"
                                 "newmtl Shiny\n"
                                 "Kd 0.25 0.5 0.75\n"
                                 "Ks 1 1 1\n"
                                 "Ns 250\n"
                                 "map_Kd -s 1 1 1 -o 0 0 albedo.png\n"
                                 "map_Pr rough.png\n"
                                 "map_Bump -bm 0.5 albedo.png\n"
                                 "\n"
                                 "newmtl Metal\n"
                                 "Kd 0.02 0.02 0.02\n"
                                 "Ks 0.9 0.9 0.9\n"
                                 "Pr 0.125\n"
                                 "Ns 1000\n"
                                 "map_Ke missing_from_disk.png\n"
                                 "\n"
                                 "newmtl Plastic\n"
                                 "Kd 0.5\n"
                                 "Pm 0.75\n"
                                 "Ns 0\n");
    // Materials interleave, so a per-run reader would emit four draws here;
    // the buckets must fold them back into one draw per material inside the
    // object.
    write_file(dir / "cube.obj",
               "mtllib cube.mtl\n"
               "o Body\n"
               "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 2 0 0\nv 2 1 0\n"
               "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
               "vn 0 0 1\n"
               "usemtl Shiny\nf 1/1/1 2/2/1 3/3/1\n"
               "usemtl Metal\nf 1/1/1 3/3/1 4/4/1\n"
               "usemtl Shiny\nf 2/2/1 5/1/1 6/3/1\n"
               "o Tail\n"
               "usemtl Plastic\nf 2/2/1 6/3/1 3/3/1\n");

    ObjImportReport report;
    const auto scene = import_obj_preview(dir / "cube.obj", {}, &report);
    check_ranges(scene);
    require(report.materials == 3, "the material library was not read");
    require(scene.objects.size() == 2, "o records did not become objects");
    require(scene.objects[0].name == "Body" && scene.objects[1].name == "Tail",
            "object names were lost");
    require(scene.objects[0].draw_count == 2,
            "interleaved usemtl was not folded per material");
    require(scene.objects[1].draw_count == 1,
            "the second object lost its draw");
    require(scene.draws.size() == 3,
            "expected one draw per material per object");

    const auto &shiny = scene.draws[0];
    require(shiny.index_count == 6, "the two Shiny faces were not merged");
    require(near(shiny.base_color.x, 0.25F) && near(shiny.base_color.z, 0.75F),
            "Kd was lost");
    // Ns = 1000*(1-r)^2 is the convention this reader inverts, so 250 -> 0.5.
    require(near(shiny.roughness, 0.5F),
            "Ns 250 did not map to roughness 0.5");
    // Kd is bright, so `Ks 1 1 1` is a Phong highlight and not a metal.
    require(near(shiny.metallic, 0.0F),
            "a bright Kd with Ks 1 1 1 was read as metal");
    require(shiny.textures[0] >= 0 && shiny.textures[1] >= 0 &&
                shiny.textures[3] >= 0,
            "maps were not loaded");
    require(shiny.textures[3] == shiny.textures[0],
            "the same image decoded twice");
    require(shiny.textures[2] < 0 && shiny.textures[4] < 0 &&
                shiny.textures[5] < 0,
            "an unset channel got a texture");
    require(scene.textures.size() == 2, "expected exactly two decoded images");

    const auto &albedo =
        scene.textures[static_cast<std::size_t>(shiny.textures[0])];
    require(albedo.width == 2 && albedo.height == 2,
            "albedo decoded at the wrong size");
    // PreviewTexture is bottom-left, the PNG is top-left, so row 0 is the
    // PNG's last row. Getting this backwards is what puts a texture on upside
    // down.
    require(albedo.rgba[0] == 70 && albedo.rgba[1] == 80 &&
                albedo.rgba[2] == 90,
            "rows were not flipped on decode");
    require(albedo.rgba[8] == 10, "the flipped image lost its top row");

    const auto &metal = scene.draws[1];
    require(near(metal.roughness, 0.125F), "Pr did not win over Ns");
    require(near(metal.metallic, 0.9F),
            "a black Kd under a bright Ks was not read as metal");
    require(metal.textures[5] < 0,
            "a map that is not on disk became a texture");

    const auto &plastic = scene.draws[2];
    require(near(plastic.base_color.y, 0.5F),
            "the single-value Kd shorthand was not read");
    require(near(plastic.metallic, 0.75F), "Pm was lost");
    require(near(plastic.roughness, 1.0F), "Ns 0 did not map to roughness 1");

    bool warned = false;
    for (const auto &warning : report.warnings)
        if (warning.find("missing_from_disk.png") != std::string::npos)
            warned = true;
    require(warned, "a missing texture was not reported");

    // The same file through the dispatcher, which is what the viewport calls.
    GltfImportReport dispatch;
    const auto loaded = load_scene_file(dir / "cube.obj", &dispatch);
    check_ranges(loaded);
    require(loaded.draws.size() == 3 && loaded.textures.size() == 2,
            "load_scene_file dropped the materials");
    require(!dispatch.warnings.empty(),
            "load_scene_file swallowed the import warnings");
    bool any_uv = false;
    for (const auto &vertex : loaded.vertices)
        if (vertex.u != 0.0F || vertex.v != 0.0F)
            any_uv = true;
    require(any_uv, "load_scene_file still reports every UV as zero");

    // Losing the library costs the materials and nothing else.
    std::filesystem::remove(dir / "cube.mtl");
    ObjImportReport orphan;
    const auto without = import_obj_preview(dir / "cube.obj", {}, &orphan);
    check_ranges(without);
    require(without.indices.size() == 12, "a missing .mtl cost the geometry");
    require(without.textures.empty() && !orphan.warnings.empty(),
            "a missing .mtl was not reported");
    std::filesystem::remove_all(dir);
}

void malformed_input_is_rejected() {
    // A vt index past the end of the vt table is as dangerous as a bad v
    // index.
    rejects(
        [&] {
            (void)import_obj_preview_source(
                "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nf 1/1 2/2 3/1\n", {},
                "Bad");
        },
        "out-of-range vt accepted");
    rejects(
        [&] {
            (void)import_obj_preview_source(
                "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1//1 2//1 3//1\n", {}, "Bad");
        },
        "out-of-range vn accepted");
    rejects(
        [&] {
            (void)import_obj_preview_source(
                "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1/1/1/1 2 3\n", {}, "Bad");
        },
        "a four-component corner accepted");
    rejects(
        [&] {
            (void)import_obj_preview_source(
                "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 0 1 2\n", {}, "Bad");
        },
        "index zero accepted");
    rejects(
        [&] {
            (void)import_obj_preview_source(
                "v 0 0 0\nv 1 0 0\nv 0 1 0\nf -4 -2 -1\n", {}, "Bad");
        },
        "an unresolvable negative index accepted");
    rejects(
        [&] {
            (void)import_obj_preview_source("v 0 0 inf\nf 1 1 1\n", {}, "Bad");
        },
        "a non-finite position accepted");
    rejects(
        [&] {
            (void)import_obj_preview_source("v 0 0 0\nv 1 0 0\nf 1 2\n", {},
                                            "Bad");
        },
        "a two-corner face accepted");
    rejects([&] { (void)import_obj_preview_source("v 0 0 0\n", {}, "Bad"); },
            "a file with no faces accepted");
    rejects(
        [&] {
            (void)import_obj_preview(
                "/nonexistent/formwright/does_not_exist.obj");
        },
        "a missing file accepted");

    constexpr std::string_view triangle =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvn 0 0 1\nf 1/1/1 2/1/1 3/1/1\n";
    ObjLimits bytes;
    bytes.max_bytes = 4;
    rejects(
        [&] { (void)import_obj_preview_source(triangle, {}, "Big", bytes); },
        "byte limit ignored");
    ObjLimits texcoords;
    texcoords.max_texcoords = 0;
    rejects(
        [&] {
            (void)import_obj_preview_source(triangle, {}, "Big", texcoords);
        },
        "texcoord limit ignored");
    ObjLimits normals;
    normals.max_normals = 0;
    rejects(
        [&] { (void)import_obj_preview_source(triangle, {}, "Big", normals); },
        "normal limit ignored");
    ObjLimits positions;
    positions.max_positions = 2;
    rejects(
        [&] {
            (void)import_obj_preview_source(triangle, {}, "Big", positions);
        },
        "position limit ignored");
    ObjLimits triangles;
    triangles.max_triangles = 0;
    rejects(
        [&] {
            (void)import_obj_preview_source(triangle, {}, "Big", triangles);
        },
        "triangle limit ignored");
    // One `f` line may otherwise name every corner in the file at once.
    ObjLimits corners;
    corners.max_face_corners = 3;
    rejects(
        [&] {
            (void)import_obj_preview_source(
                "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nf 1 2 3 4\n", {}, "Big",
                corners);
        },
        "face corner limit ignored");

    // A degenerate triangle is bad geometry, not a malformed file: the display
    // path keeps it rather than refusing to open a million-vertex sculpt over
    // one.
    const auto degenerate = import_obj_preview_source(
        "v 0 0 0\nv 1 0 0\nv 2 0 0\nf 1 2 3\n", {}, "Flat");
    require(degenerate.indices.size() == 3,
            "a degenerate face stopped the import");
    require(near(degenerate.vertices[0].normal.y, 1.0F),
            "a degenerate face left an unnormalised normal");

    // Records the reader does not model, and a usemtl nobody defined, are
    // skipped.
    ObjImportReport report;
    const auto odd = import_obj_preview_source(
        "s off\nl 1 2\np 1\nusemtl ghost\nv 0 0 0 1 0 0\nv 1 0 0 0 1 0\nv 0 1 "
        "0 0 0 1\nf +1 2 3\r\n",
        {}, "Odd", {}, &report);
    require(odd.indices.size() == 3,
            "vertex colours or a stray record stopped the import");
    require(odd.draws.size() == 1 && near(odd.draws[0].roughness, 0.5F),
            "an undefined usemtl did not fall back");
    require(!report.warnings.empty(), "an undefined usemtl was not reported");
}

// max_bytes is now 512MiB, sized so max_positions is actually reachable. That
// raises the ceiling on what one malformed `f` line can accumulate before the
// triangle count is consulted, so both readers must bound the corner list as
// they build it rather than after.
void face_corner_limit_is_enforced_before_allocating() {
    dcc::ObjLimits limits;
    limits.max_face_corners = 16;
    std::string source = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf";
    for (int i = 0; i < 64; ++i)
        source += " 1";
    source += "\n";
    for (const bool transactional : {true, false}) {
        bool threw = false;
        try {
            if (transactional)
                static_cast<void>(
                    dcc::import_obj(source, dcc::MeshId{1}, "m", limits));
            else
                static_cast<void>(
                    dcc::import_obj_preview_source(source, ".", "m", limits));
        } catch (const std::exception &) {
            threw = true;
        }
        require(threw, transactional
                           ? "transactional reader accepted an over-long face"
                           : "preview reader accepted an over-long face");
    }
}

// ---------------------------------------------------------------------------
// Streaming. Both readers pull one line at a time, so a document larger than
// comfortable memory can be imported without ever being held whole. What must
// hold is that streaming changes nothing about the result: the same bytes must
// produce the same scene however they arrived, including when a chunk boundary
// lands in the middle of a record.
// ---------------------------------------------------------------------------

std::string generated_obj(std::size_t quads) {
    std::ostringstream out;
    out << "# generated\no Grid\n";
    for (std::size_t i = 0; i < quads; ++i) {
        const float x = static_cast<float>(i);
        out << "v " << x << " 0 0\nv " << (x + 1.0F) << " 0 0\nv "
            << (x + 1.0F) << " 1 0\nv " << x << " 1 0\n";
    }
    for (std::size_t i = 0; i < quads; ++i) {
        out << "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n";
    }
    for (std::size_t i = 0; i < quads; ++i) {
        const auto base = i * 4 + 1;
        out << "f " << base << '/' << base << ' ' << (base + 1) << '/'
            << (base + 1) << ' ' << (base + 2) << '/' << (base + 2) << ' '
            << (base + 3) << '/' << (base + 3) << "\n";
    }
    return out.str();
}

void streaming_matches_the_in_memory_reader() {
    const auto source = generated_obj(64);
    const auto expected = import_obj_preview_source(source, {}, "Grid");

    // A chunk far smaller than a line, so every record straddles a boundary
    // and the carry path runs on nearly all of them. This is the case a naive
    // buffered reader silently truncates.
    for (const std::size_t chunk : {4U, 7U, 64U, 4096U}) {
        ObjLimits limits;
        limits.stream_chunk_bytes = chunk;
        std::istringstream input{source};
        const auto streamed =
            import_obj_preview_stream(input, {}, "Grid", limits);
        check_ranges(streamed);
        require(streamed.vertices.size() == expected.vertices.size(),
                "streamed vertex count differs");
        require(streamed.indices == expected.indices,
                "streamed indices differ");
        require(streamed.objects.size() == expected.objects.size(),
                "streamed objects differ");
        for (std::size_t i = 0; i < streamed.vertices.size(); ++i)
            require(streamed.vertices[i] == expected.vertices[i],
                    "a streamed vertex differs");

        std::istringstream again{source};
        const auto transaction =
            import_obj_stream(again, MeshId{5}, "Grid", limits);
        const auto in_memory = import_obj(source, MeshId{5}, "Grid");
        Scene a, b;
        require(!a.apply(transaction) && !b.apply(in_memory),
                "streamed transaction did not apply");
        require(a.canonical_state() == b.canonical_state(),
                "streaming changed the canonical state");
    }

    // A document with no trailing newline must not lose its last record, and a
    // trailing newline must not invent an empty one.
    auto clipped = source;
    require(clipped.back() == '\n', "fixture should end in a newline");
    clipped.pop_back();
    std::istringstream input{clipped};
    const auto streamed = import_obj_preview_stream(input, {}, "Grid");
    require(streamed.indices == expected.indices,
            "a missing trailing newline lost a face");
}

// Geometry only, which is what the large fixture wants: vt records double the
// parse cost and the UV path is already covered above.
std::string generated_geometry_obj(std::size_t quads) {
    std::ostringstream out;
    out << "# generated\no Grid\n";
    for (std::size_t i = 0; i < quads; ++i) {
        const float x = static_cast<float>(i);
        out << "v " << x << " 0 0\nv " << (x + 1.0F) << " 0 0\nv "
            << (x + 1.0F) << " 1 0\nv " << x << " 1 0\n";
    }
    for (std::size_t i = 0; i < quads; ++i) {
        const auto base = i * 4 + 1;
        out << "f " << base << ' ' << (base + 1) << ' ' << (base + 2) << ' '
            << (base + 3) << "\n";
    }
    return out.str();
}

// The point of the exercise: a file large relative to the buffer that reads
// it. The absolute size matters less than the ratio -- at a 64KiB chunk this
// is around a hundred refills, so the carry path runs on real data rather than
// on a fixture that happens to fit. It is deliberately not tens of megabytes:
// this test also runs in the ASan job, where the fixture size is paid for
// twice over.
constexpr std::size_t kLargeBlocks = 128, kLargeQuadsPerBlock = 1024;

void a_large_file_streams_within_its_buffer() {
    const auto dir =
        std::filesystem::temp_directory_path() /
        ("formwright_obj_stream_test." + std::to_string(FORMWRIGHT_TEST_PID));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto path = dir / "large.obj";
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        // Written in blocks rather than built in one string, so the test
        // itself does not hold the document it is checking is not held.
        for (std::size_t block = 0; block < kLargeBlocks; ++block) {
            const auto text = generated_geometry_obj(kLargeQuadsPerBlock);
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
        }
        require(static_cast<bool>(out), "could not write the large fixture");
    }
    const auto size = std::filesystem::file_size(path);

    ObjLimits limits;
    limits.stream_chunk_bytes = 64U * 1024U;
    require(size > 64U * limits.stream_chunk_bytes,
            "the fixture is not large against the chunk");
    // The byte limit still applies to a stream, and still describes the
    // document rather than what is resident.
    limits.max_bytes = static_cast<std::size_t>(size);
    ObjImportReport report;
    const auto scene = import_obj_preview(path, limits, &report);
    check_ranges(scene);
    require(report.positions == kLargeBlocks * kLargeQuadsPerBlock * 4U,
            "the large file lost positions");
    require(report.triangles == kLargeBlocks * kLargeQuadsPerBlock * 2U,
            "the large file lost triangles");

    // One byte under the document's size is a rejection, and it is the stream
    // that notices: nothing had to be resident for the limit to mean
    // something.
    limits.max_bytes = static_cast<std::size_t>(size) - 1U;
    rejects([&] { (void)import_obj_preview(path, limits); },
            "the byte limit was ignored for a file");
    {
        // Closed before the directory goes: Windows will not delete a file
        // that is still open.
        std::ifstream raw(path, std::ios::binary);
        rejects(
            [&] { (void)import_obj_preview_stream(raw, {}, "Large", limits); },
            "the byte limit was ignored for a stream");
    }
    std::filesystem::remove_all(dir);
}

void an_over_long_line_is_rejected() {
    // A document with no newline at all is one line as long as the file.
    // Without a ceiling the streaming reader would accumulate all of it, which
    // is exactly the allocation streaming exists to avoid.
    std::string source = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3 ";
    source.append(4096, 'x');
    ObjLimits limits;
    limits.max_line_bytes = 64;
    limits.stream_chunk_bytes = 16;
    std::istringstream input{source};
    rejects(
        [&] { (void)import_obj_preview_stream(input, {}, "Long", limits); },
        "the streaming reader accepted an over-long line");
    rejects(
        [&] { (void)import_obj_preview_source(source, {}, "Long", limits); },
        "the in-memory reader accepted an over-long line");
    // Applied identically to both readers, so a document parses the same
    // either way; the transactional reader is bounded too.
    rejects([&] { (void)import_obj(source, MeshId{1}, "Long", limits); },
            "the transactional reader accepted an over-long line");
}

// ---------------------------------------------------------------------------
// Metadata that used to be dropped.
// ---------------------------------------------------------------------------

void smoothing_groups_split_generated_normals() {
    // Two triangles meeting along the shared edge 2-3 at a right angle. With
    // no authored vn the normal is generated, so what the file says about
    // smoothing is the only thing that decides whether the seam reads as a
    // crease.
    constexpr std::string_view bend =
        "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 1 1 1\nv 0 1 1\n"
        "f 1 2 3\nf 3 4 5\n";

    // Said nothing: the old behaviour, one averaged normal per position.
    ObjImportReport quiet;
    const auto smooth =
        import_obj_preview_source(bend, {}, "Bend", {}, &quiet);
    check_ranges(smooth);
    require(quiet.smoothing_groups == 0,
            "a file with no s record reported a group");
    require(smooth.vertices.size() == 5,
            "a file with no s record split its vertices");

    // Said `s off`: every face flat, so no position is shared between them.
    ObjImportReport flat_report;
    const auto flat =
        import_obj_preview_source(std::string("s off\n") + std::string(bend),
                                  {}, "Bend", {}, &flat_report);
    check_ranges(flat);
    require(flat.vertices.size() == 6,
            "s off did not flat-shade the two faces apart");
    require(flat_report.smoothing_groups == 0,
            "s off is not a numbered group");
    // Flat means each triangle's normal is its own face normal.
    require(near(std::abs(flat.vertices[flat.indices[0]].normal.z), 1.0F),
            "the first face is not flat");
    require(near(std::abs(flat.vertices[flat.indices[3]].normal.y), 1.0F),
            "the second face is not flat");

    // Two different numbered groups behave like `s off` across the boundary...
    ObjImportReport split;
    const auto grouped = import_obj_preview_source(
        "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 1 1 1\nv 0 1 1\n"
        "s 1\nf 1 2 3\ns 2\nf 3 4 5\n",
        {}, "Bend", {}, &split);
    check_ranges(grouped);
    require(split.smoothing_groups == 2, "two s groups were not counted");
    require(grouped.vertices.size() == 6,
            "two smoothing groups shared a generated normal");

    // ...while one group shared by both faces welds them, as before.
    const auto welded = import_obj_preview_source(
        "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 1 1 1\nv 0 1 1\n"
        "s 1\nf 1 2 3\ns 1\nf 3 4 5\n",
        {}, "Bend");
    require(welded.vertices.size() == 5,
            "one smoothing group split what it should have welded");

    // An authored vn outranks the group: the file already said what it wanted.
    const auto authored = import_obj_preview_source(
        "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 1 1 1\nv 0 1 1\nvn 0 0 1\n"
        "s 1\nf 1//1 2//1 3//1\ns 2\nf 3//1 4//1 5//1\n",
        {}, "Bend");
    require(authored.vertices.size() == 5,
            "a smoothing group split corners that named a vn");
}

void groups_nest_under_the_object_they_appeared_in() {
    // `o` and `g` together: the groups are subdivisions of the object, and
    // PreviewObject::parent is where that structure lives.
    const auto nested =
        import_obj_preview_source("v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
                                  "o Body\n"
                                  "g lower\nf 1 2 3\n"
                                  "g upper\nf 1 3 4\n",
                                  {}, "Nested");
    check_ranges(nested);
    require(nested.objects.size() == 3,
            "o with two g records did not produce three nodes");
    require(nested.objects[0].name == "Body" && nested.objects[0].parent == -1,
            "the object lost its place");
    require(nested.objects[0].draw_count == 0,
            "the parent object claimed its children's draws");
    require(nested.objects[0].type == PreviewObjectType::empty,
            "an empty parent is not a mesh");
    require(nested.objects[1].name == "lower" && nested.objects[1].parent == 0,
            "the first g did not nest");
    require(nested.objects[2].name == "upper" && nested.objects[2].parent == 0,
            "the second g did not nest");
    require(nested.objects[1].draw_count == 1 &&
                nested.objects[2].draw_count == 1,
            "a group lost its draw");

    // A `g` that repeats the object's name adds nothing, and several exporters
    // emit exactly that pair; it must not produce a redundant child.
    const auto echoed = import_obj_preview_source(
        "v 0 0 0\nv 1 0 0\nv 1 1 0\no Cube\ng Cube\nf 1 2 3\n", {}, "Echo");
    require(echoed.objects.size() == 1,
            "g repeating the object name made a redundant node");
    require(echoed.objects[0].name == "Cube",
            "the echoed group renamed the object");

    // A file that only ever says `g` still gets top-level objects, as before.
    const auto flat = import_obj_preview_source(
        "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\ng one\nf 1 2 3\ng two\nf 1 3 4\n",
        {}, "Flat");
    require(flat.objects.size() == 2,
            "a g-only file did not produce two objects");
    require(flat.objects[0].parent == -1 && flat.objects[1].parent == -1,
            "a g-only file invented a parent");
}

} // namespace

int main() {
    // Each case is named on failure: an exception escaping main is only
    // 0xc0000409 on Windows, with no hint of which case threw or why.
    const std::pair<const char *, void (*)()> cases[]{
        {"transactional_reader_is_unchanged",
         transactional_reader_is_unchanged},
        {"uvs_and_index_forms", uvs_and_index_forms},
        {"materials_and_textures", materials_and_textures},
        {"malformed_input_is_rejected", malformed_input_is_rejected},
        {"face_corner_limit_is_enforced_before_allocating",
         face_corner_limit_is_enforced_before_allocating},
        {"streaming_matches_the_in_memory_reader",
         streaming_matches_the_in_memory_reader},
        {"a_large_file_streams_within_its_buffer",
         a_large_file_streams_within_its_buffer},
        {"an_over_long_line_is_rejected", an_over_long_line_is_rejected},
        {"smoothing_groups_split_generated_normals",
         smoothing_groups_split_generated_normals},
        {"groups_nest_under_the_object_they_appeared_in",
         groups_nest_under_the_object_they_appeared_in},
    };
    for (const auto &[name, run] : cases) {
        try {
            run();
        } catch (const std::exception &error) {
            std::cerr << name << ": " << error.what() << '\n';
            return 1;
        }
    }
    std::cout << "OBJ I/O tests passed\n";
}
