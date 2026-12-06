#include "dcc/gltf_io.hpp"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "cgltf.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace dcc;

namespace {

// A 2x2 RGBA PNG whose green and blue channels differ per texel, so the
// metallic-roughness split and the row flip are both observable:
//   PNG row 0 (top):    G=100 B=200 | G=110 B=210
//   PNG row 1 (bottom): G=120 B=220 | G=130 B=230
constexpr const char *kPng2x2 =
    "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAYAAABytg0kAAAAGklEQVR4nGPkSjnxn4uLi4FFR"
    "ESEgYuLiwEAJEICs5nFP0YAAAAASUVORK5CYII=";

// One triangle: positions, normals, UVs, then three 16-bit indices. Encoded as
// a data URI so the fixture needs no sidecar files.
constexpr const char *kBufferB64 =
    "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA" // 3 positions, 36 bytes
    "AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/" // 3 normals,   36 bytes
    "AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/"                 // 3 uvs,       24 bytes
    "AAABAAIA";                                        // 3 indices,    6 bytes

std::string gltf_document() {
    std::string json = R"({
  "asset": {"version": "2.0"},
  "scene": 0,
  "scenes": [{"nodes": [0]}],
  "nodes": [
    {"name": "Parent", "children": [1]},
    {"name": "Child", "mesh": 0, "translation": [0.0, 2.0, 0.0]}
  ],
  "meshes": [{"primitives": [{
    "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
    "indices": 3, "material": 0}]}],
  "materials": [{"pbrMetallicRoughness": {
    "baseColorFactor": [0.25, 0.5, 0.75, 1.0],
    "metallicFactor": 0.5, "roughnessFactor": 0.25,
    "metallicRoughnessTexture": {"index": 0}}}],
  "textures": [{"source": 0}],
  "images": [{"uri": "data:image/png;base64,PNG_B64"}],
  "buffers": [{"byteLength": 102,
    "uri": "data:application/octet-stream;base64,BUF_B64"}],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0,  "byteLength": 36},
    {"buffer": 0, "byteOffset": 36, "byteLength": 36},
    {"buffer": 0, "byteOffset": 72, "byteLength": 24},
    {"buffer": 0, "byteOffset": 96, "byteLength": 6}
  ],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"},
    {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC2"},
    {"bufferView": 3, "componentType": 5123, "count": 3, "type": "SCALAR"}
  ]
})";
    json.replace(json.find("PNG_B64"), 7, kPng2x2);
    json.replace(json.find("BUF_B64"), 7, kBufferB64);
    return json;
}

std::filesystem::path write_temp(const std::string &name,
                                 const std::string &content) {
    const auto path = std::filesystem::temp_directory_path() / name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    return path;
}

void test_extension_detection() {
    assert(is_gltf_path("a.gltf"));
    assert(is_gltf_path("a.glb"));
    assert(is_gltf_path("MIXED.GlTF"));
    assert(!is_gltf_path("a.obj"));
    assert(!is_gltf_path("a.andmesh"));
}

void test_export_rejects_wrong_extension() {
    bool rejected = false;
    try {
        export_gltf(std::filesystem::temp_directory_path() /
                        "formwright-invalid.obj",
                    make_cube_preview());
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    assert(rejected);
}

void test_import() {
    const auto path = write_temp("formwright_test_import.gltf", gltf_document());
    GltfImportReport report;
    const auto scene = import_gltf(path, {}, &report);

    assert(scene.vertices.size() == 3);
    assert(scene.indices.size() == 3);
    assert(scene.draws.size() == 1);

    // Node hierarchy survives, so the outliner shows the file's own structure.
    assert(scene.objects.size() == 2);
    assert(scene.objects[0].name == "Parent");
    assert(scene.objects[1].name == "Child");
    assert(scene.objects[1].parent == 0);
    assert(scene.objects[0].draw_count == 0 &&
           scene.objects[1].draw_count == 1);

    const auto &draw = scene.draws[0];
    // The whole point of the V5 format: roughness and metallic are separate
    // textures, not one averaged scalar each.
    assert(draw.textures[0] == -1); // no base colour texture in this fixture
    assert(draw.textures[1] >= 0);  // roughness, from G
    assert(draw.textures[2] >= 0);  // metallic, from B
    assert(draw.textures[1] != draw.textures[2]);
    assert(draw.textures[3] == -1 && draw.textures[5] == -1);
    assert(draw.albedo_texture() == draw.textures[0]);
    assert(scene.textures.size() == 2);

    const auto &rough =
        scene.textures[static_cast<std::size_t>(draw.textures[1])];
    const auto &metal =
        scene.textures[static_cast<std::size_t>(draw.textures[2])];
    assert(rough.width == 2 && rough.height == 2);

    // Stored bottom-left, so row 0 is the PNG's bottom row: G=120 then G=130.
    assert(rough.rgba[0] == 120 && rough.rgba[4] == 130);
    // ...and the PNG's top row lands in row 1.
    assert(rough.rgba[8] == 100 && rough.rgba[12] == 110);
    // Blue for metallic, same flip.
    assert(metal.rgba[0] == 220 && metal.rgba[4] == 230);
    assert(metal.rgba[8] == 200 && metal.rgba[12] == 210);
    // The extracted scalar is splatted across RGB so one shader path reads .r.
    assert(rough.rgba[0] == rough.rgba[1] && rough.rgba[1] == rough.rgba[2]);
    assert(rough.rgba[3] == 255);

    // One image referenced under two roles decodes once per role, and no more.
    assert(report.textures == 2);
    assert(report.primitives == 1 && report.skipped_primitives == 0);

    std::filesystem::remove(path);
}

void test_uv_offset_is_normalized() {
    // glTF does not require UVs in the unit square and real assets rely on
    // that: DamagedHelmet.glb stores v in [1.0006, 1.9987]. Sampling wraps so
    // the mesh still shades, but the UV-space paint passes rasterise a_uv*2-1
    // into clip space, so an offset atlas is invisible to them and painting
    // silently does nothing. A whole-tile shift must be removed on import.
    std::string json = gltf_document();
    // Replace the UV buffer with the same coords pushed one tile up in v.
    const std::string original = "AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/";
    const std::string shifted =
        "AAAAAAAAgD8AAIA/AACAPwAAAAAAAABA"; // (0,1) (1,1) (0,2)
    const auto at = json.find(original);
    assert(at != std::string::npos);
    json.replace(at, original.size(), shifted);
    const auto path = write_temp("formwright_test_uvoffset.gltf", json);
    const auto scene = import_gltf(path);
    for (const auto &vertex : scene.vertices) {
        assert(vertex.v >= 0.0F && vertex.v <= 1.0F);
        assert(vertex.u >= 0.0F && vertex.u <= 1.0F);
    }
    std::filesystem::remove(path);
}

void test_uv_tiling_is_preserved_and_reported() {
    std::string json = gltf_document();
    const auto decode = [](std::string_view encoded) {
        constexpr std::string_view alphabet =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::vector<std::uint8_t> bytes;
        for (std::size_t i = 0; i < encoded.size(); i += 4U) {
            std::uint32_t value = 0;
            int valid = 0;
            for (std::size_t j = 0; j < 4U; ++j) {
                const auto c = encoded[i + j];
                if (c == '=') {
                    value <<= 6U;
                    continue;
                }
                const auto at = alphabet.find(c);
                assert(at != std::string_view::npos);
                value = (value << 6U) | static_cast<std::uint32_t>(at);
                ++valid;
            }
            for (int shift = 16; shift >= 0; shift -= 8)
                if (valid > 1 + shift / 8)
                    bytes.push_back(static_cast<std::uint8_t>(value >> shift));
        }
        return bytes;
    };
    const auto encode = [](const std::vector<std::uint8_t> &bytes) {
        constexpr char alphabet[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        for (std::size_t i = 0; i < bytes.size(); i += 3U) {
            const auto left = bytes.size() - i;
            const auto value =
                (static_cast<std::uint32_t>(bytes[i]) << 16U) |
                (left > 1U ? static_cast<std::uint32_t>(bytes[i + 1U]) << 8U
                           : 0U) |
                (left > 2U ? static_cast<std::uint32_t>(bytes[i + 2U]) : 0U);
            out.push_back(alphabet[(value >> 18U) & 63U]);
            out.push_back(alphabet[(value >> 12U) & 63U]);
            out.push_back(left > 1U ? alphabet[(value >> 6U) & 63U] : '=');
            out.push_back(left > 2U ? alphabet[value & 63U] : '=');
        }
        return out;
    };
    const auto marker = json.find("data:application/octet-stream;base64,");
    assert(marker != std::string::npos);
    const auto begin =
        marker + std::string("data:application/octet-stream;base64,").size();
    const auto end = json.find('"', begin);
    assert(end != std::string::npos);
    auto bytes = decode(std::string_view(json).substr(begin, end - begin));
    assert(bytes.size() == 102U);
    const auto put_float = [&](std::size_t offset, float value) {
        const auto bits = std::bit_cast<std::uint32_t>(value);
        for (int byte = 0; byte < 4; ++byte)
            bytes[offset + static_cast<std::size_t>(byte)] =
                static_cast<std::uint8_t>(bits >> (byte * 8));
    };
    put_float(72U, 0.F);
    put_float(76U, 0.F);
    put_float(80U, 2.F);
    put_float(84U, 0.F);
    put_float(88U, 0.F);
    put_float(92U, 2.F);
    json.replace(begin, end - begin, encode(bytes));
    const auto path = write_temp("formwright_test_uvtiling.gltf", json);
    GltfImportReport report;
    const auto scene = import_gltf(path, {}, &report);
    assert(scene.vertices[0].u == 0.F && scene.vertices[1].u == 2.F &&
           scene.vertices[2].v == 2.F);
    bool reported = false;
    for (const auto &warning : report.warnings)
        if (warning.find("more than one tile") != std::string::npos)
            reported = true;
    assert(reported);
    std::filesystem::remove(path);
}

void test_rejects_garbage() {
    // A real file from the user's own project turned out to be 4KB of spaces;
    // that must be an error, not an empty scene.
    const auto path =
        write_temp("formwright_test_garbage.gltf", std::string(4096, ' '));
    bool threw = false;
    try {
        (void)import_gltf(path);
    } catch (const std::exception &) {
        threw = true;
    }
    assert(threw);
    std::filesystem::remove(path);
}

void test_rejects_unsafe_accessor_layout_before_cgltf_validation() {
    auto json = gltf_document();
    const auto marker = std::string("\"byteOffset\": 0,  \"byteLength\": 36");
    const auto at = json.find(marker);
    assert(at != std::string::npos);
    json.replace(at, marker.size(), "\"byteOffset\": 1,  \"byteLength\": 36");
    const auto path =
        write_temp("formwright_test_misaligned_accessor.gltf", json);
    bool threw = false;
    try {
        (void)import_gltf(path);
    } catch (const std::exception &) {
        threw = true;
    }
    assert(threw);
    std::filesystem::remove(path);
}

void test_rejects_absurd_declared_buffer_size() {
    auto json = gltf_document();
    const auto at = json.find("\"byteLength\": 102");
    assert(at != std::string::npos);
    json.replace(at, std::string("\"byteLength\": 102").size(),
                 "\"byteLength\": 9223372036854775807");
    const auto path = write_temp("formwright_test_huge_buffer.gltf", json);
    bool threw = false;
    try {
        (void)import_gltf(path);
    } catch (const std::exception &) {
        threw = true;
    }
    assert(threw);
    std::filesystem::remove(path);

    json = gltf_document();
    const auto oversized_at = json.find("\"byteLength\": 102");
    assert(oversized_at != std::string::npos);
    json.replace(oversized_at, std::string("\"byteLength\": 102").size(),
                 "\"byteLength\": 184467440737095516160");
    const auto overflow_path =
        write_temp("formwright_test_overflow_buffer.gltf", json);
    bool rejected_before_load = false;
    try {
        (void)import_gltf(overflow_path);
    } catch (const std::exception &error) {
        rejected_before_load = std::string_view(error.what())
                                   .find("byteLength exceeds safety limit") !=
                               std::string_view::npos;
    }
    assert(rejected_before_load);
    std::filesystem::remove(overflow_path);
}

void test_missing_geometry_is_an_error() {
    const std::string empty = R"({"asset":{"version":"2.0"},"scene":0,)"
                              R"("scenes":[{"nodes":[]}],"nodes":[]})";
    const auto path = write_temp("formwright_test_empty.gltf", empty);
    bool threw = false;
    try {
        (void)import_gltf(path);
    } catch (const std::exception &) {
        threw = true;
    }
    assert(threw);
    std::filesystem::remove(path);
}

PreviewScene export_source() {
    PreviewScene source;
    source.vertices = {
        {{0.F, 0.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 0.F},
        {{1.F, 0.F, 0.F}, {0.F, 0.F, 1.F}, 1.F, 0.F},
        {{0.F, 1.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 1.F},
    };
    source.indices = {0, 1, 2};
    source.draws.push_back(PreviewDraw{0, 3, {0.2F, 0.4F, 0.6F}, 0.3F, 0.7F});
    return source;
}

PreviewScene multi_object_export_source() {
    PreviewScene source;
    source.vertices = {
        {{0.F, 0.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 0.F},
        {{1.F, 0.F, 0.F}, {0.F, 0.F, 1.F}, 1.F, 0.F},
        {{0.F, 1.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 1.F},
        {{2.F, 0.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 0.F},
        {{3.F, 0.F, 0.F}, {0.F, 0.F, 1.F}, 1.F, 0.F},
        {{2.F, 1.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 1.F},
    };
    source.indices = {0, 1, 2, 3, 4, 5};
    source.draws.push_back(PreviewDraw{0, 3, {0.2F, 0.4F, 0.6F}, 0.3F, 0.7F});
    source.draws.push_back(PreviewDraw{3, 3, {0.7F, 0.3F, 0.1F}, 0.8F, 0.1F});
    source.objects.push_back({"Root \"group\"", 0, 0, -1,
                              PreviewNodeKind::collection,
                              PreviewObjectType::empty});
    source.objects.push_back({"First", 0, 1, 0});
    source.objects.push_back({"Second", 1, 1, -1});
    return source;
}

std::string read_text(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
}

void test_multi_object_export_is_deterministic() {
    const auto source = multi_object_export_source();
    const auto first =
        std::filesystem::temp_directory_path() / "formwright_multi_first.gltf";
    const auto second =
        std::filesystem::temp_directory_path() / "formwright_multi_second.gltf";
    export_gltf(first, source);
    export_gltf(second, source);
    assert(read_text(first) == read_text(second));

    const auto loaded = import_gltf(first);
    assert(loaded.objects.size() == 3);
    assert(loaded.objects[0].name == "Root \"group\"");
    assert(loaded.objects[1].name == "First" && loaded.objects[1].parent == 0);
    assert(loaded.objects[2].name == "Second" &&
           loaded.objects[2].parent == -1);
    assert(loaded.objects[0].draw_count == 0);
    assert(loaded.objects[1].draw_count == 1 &&
           loaded.objects[2].draw_count == 1);
    assert(loaded.draws.size() == 2 && loaded.indices.size() == 6);
    std::filesystem::remove(first);
    std::filesystem::remove(second);
}

void test_export_rejects_lossy_ownership() {
    auto source = multi_object_export_source();
    source.objects[2].first_draw = 0;
    bool threw = false;
    try {
        export_gltf(std::filesystem::temp_directory_path() /
                        "formwright_overlap.gltf",
                    source);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);

    source = multi_object_export_source();
    source.objects.pop_back();
    threw = false;
    try {
        export_gltf(std::filesystem::temp_directory_path() /
                        "formwright_unowned.gltf",
                    source);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);

    source = multi_object_export_source();
    source.objects[0].parent = 1;
    threw = false;
    try {
        export_gltf(std::filesystem::temp_directory_path() /
                        "formwright_cycle.gltf",
                    source);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);
}

void test_export_round_trip() {
    const auto source = export_source();
    const auto path =
        std::filesystem::temp_directory_path() / "formwright_test_export.gltf";
    export_gltf(path, source);
    GltfImportReport report;
    const auto loaded = import_gltf(path, {}, &report);
    assert(loaded.vertices.size() == 3 && loaded.indices.size() == 3 &&
           loaded.draws.size() == 1);
    assert(loaded.vertices[1].u == 1.F && loaded.vertices[2].v == 1.F);
    assert(loaded.draws[0].base_color.x == source.draws[0].base_color.x);
    assert(loaded.draws[0].metallic == source.draws[0].metallic);
    assert(loaded.draws[0].roughness == source.draws[0].roughness);
    std::filesystem::remove(path);
}

void test_binary_export_round_trip() {
    const auto source = export_source();
    const auto path =
        std::filesystem::temp_directory_path() / "formwright_test_export.glb";
    export_gltf(path, source);
    std::ifstream in(path, std::ios::binary);
    std::uint8_t header[4]{};
    in.read(reinterpret_cast<char *>(header), sizeof(header));
    assert(in && header[0] == 'g' && header[1] == 'l' && header[2] == 'T' &&
           header[3] == 'F');
    const auto loaded = import_gltf(path);
    assert(loaded.vertices.size() == 3 && loaded.indices.size() == 3 &&
           loaded.draws.size() == 1);
    assert(loaded.draws[0].base_color.x == source.draws[0].base_color.x);
    in.close();
    std::filesystem::remove(path);
}

PreviewTexture solid_texture(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    PreviewTexture texture{2, 2, {}};
    for (std::size_t i = 0; i < 4; ++i)
        texture.rgba.insert(texture.rgba.end(),
                            {static_cast<std::uint8_t>(r + i),
                             static_cast<std::uint8_t>(g + i),
                             static_cast<std::uint8_t>(b + i), 255});
    return texture;
}

PreviewScene textured_export_source() {
    auto source = export_source();
    source.textures.push_back(solid_texture(10, 20, 30));
    source.textures.push_back(solid_texture(40, 40, 40));
    source.textures.push_back(solid_texture(70, 70, 70));
    source.textures.push_back(solid_texture(100, 110, 120));
    source.textures.push_back(solid_texture(130, 140, 150));
    source.draws[0].textures = {0, 1, 2, 3, -1, 4};
    return source;
}

void check_texture_export_round_trip(const std::string &extension) {
    const auto source = textured_export_source();
    const auto path = std::filesystem::temp_directory_path() /
                      ("formwright_textured" + extension);
    export_gltf(path, source);
    const auto loaded = import_gltf(path);
    assert(loaded.draws.size() == 1);
    const auto &slots = loaded.draws[0].textures;
    for (const auto channel : {0U, 1U, 2U, 3U, 5U})
        assert(slots[channel] >= 0);
    assert(slots[4] == -1);
    assert(loaded.textures[static_cast<std::size_t>(slots[0])].rgba ==
           source.textures[0].rgba);
    assert(loaded.textures[static_cast<std::size_t>(slots[1])].rgba ==
           source.textures[1].rgba);
    assert(loaded.textures[static_cast<std::size_t>(slots[2])].rgba ==
           source.textures[2].rgba);
    assert(loaded.textures[static_cast<std::size_t>(slots[3])].rgba ==
           source.textures[3].rgba);
    assert(loaded.textures[static_cast<std::size_t>(slots[5])].rgba ==
           source.textures[4].rgba);
    std::filesystem::remove(path);
}

void test_texture_export_round_trip() {
    check_texture_export_round_trip(".gltf");
    check_texture_export_round_trip(".glb");
}

// AO goes out as occlusionTexture in the red of the metallic-roughness
// image (ORM), leaving roughness and metalness where they were; extras are
// written at the root verbatim.
void test_occlusion_and_extras_export() {
    auto source = textured_export_source();
    source.textures.push_back(solid_texture(200, 0, 0));
    source.draws[0].occlusion_texture = 5;
    GltfExportOptions options;
    options.extras = R"({"formwright":{"height":{"uri":"h.png"}}})";
    const auto path =
        std::filesystem::temp_directory_path() / "formwright_occlusion.gltf";
    export_gltf(path, source, options);
    const auto text = read_text(path);
    const auto index_after = [&](const std::string &key) {
        const auto at = text.find("\"" + key + "\":{\"index\":");
        assert(at != std::string::npos);
        return std::stoi(text.substr(at + key.size() + 12));
    };
    assert(index_after("occlusionTexture") ==
           index_after("metallicRoughnessTexture"));
    assert(text.find(R"("extras":{"formwright":{"height":{"uri":"h.png"}}})") !=
           std::string::npos);
    const auto loaded = import_gltf(path);
    const auto &slots = loaded.draws[0].textures;
    assert(loaded.textures[static_cast<std::size_t>(slots[1])].rgba ==
           source.textures[1].rgba);
    assert(loaded.textures[static_cast<std::size_t>(slots[2])].rgba ==
           source.textures[2].rgba);
    std::filesystem::remove(path);
}

// A node turned 30 degrees about Y: its mesh goes out in local space and
// comes back baked into world space, normals turned the same way as the
// positions (import once turned them the inverse way).
void test_rotated_node_normals_round_trip() {
    auto source = export_source();
    const float c = std::cos(0.5235988F), s = std::sin(0.5235988F);
    PreviewObject object;
    object.name = "Turned";
    object.first_draw = 0;
    object.draw_count = 1;
    object.rest = {c, 0.F, -s, 0.F, 0.F, 1.F, 0.F, 0.F,
                   s, 0.F, c,  0.F, 0.F, 0.F, 0.F, 1.F};
    source.objects.push_back(object);
    // World space: the triangle's plane turned with the node.
    for (auto &v : source.vertices)
        v.normal = {s, 0.F, c};
    const auto path =
        std::filesystem::temp_directory_path() / "formwright_turned.gltf";
    export_gltf(path, source);
    const auto loaded = import_gltf(path);
    for (const auto &v : loaded.vertices) {
        assert(std::abs(v.normal.x - s) < 1e-4F);
        assert(std::abs(v.normal.y) < 1e-4F);
        assert(std::abs(v.normal.z - c) < 1e-4F);
    }
    std::filesystem::remove(path);
}

void test_texture_export_rejects_unrepresentable_state() {
    auto source = textured_export_source();
    source.draws[0].textures[4] = 0;
    bool threw = false;
    try {
        export_gltf(std::filesystem::temp_directory_path() /
                        "formwright_height.gltf",
                    source);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);

    source = textured_export_source();
    source.textures[2] = PreviewTexture{1, 1, {70, 70, 70, 255}};
    threw = false;
    try {
        export_gltf(std::filesystem::temp_directory_path() /
                        "formwright_mismatch.gltf",
                    source);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);
}

void test_missing_external_texture_is_reported() {
    auto json = gltf_document();
    const auto begin = json.find("data:image/png;base64,");
    assert(begin != std::string::npos);
    const auto end = json.find('"', begin);
    assert(end != std::string::npos);
    json.replace(begin, end - begin, "missing-formwright-texture.png");
    const auto path = write_temp("formwright_missing_texture.gltf", json);
    GltfImportReport report;
    const auto loaded = import_gltf(path, {}, &report);
    assert(loaded.draws[0].textures[1] == -1 &&
           loaded.draws[0].textures[2] == -1);
    assert(!report.warnings.empty());
    std::filesystem::remove(path);
}

bool near(float a, float b, float tolerance = 1.0e-4F) {
    return std::abs(a - b) <= tolerance;
}

void test_camera_and_light_export_round_trip() {
    auto source = export_source();
    source.objects.push_back({"Mesh", 0, 1});
    source.objects.push_back({"Key Light", 0, 0, 0, PreviewNodeKind::object,
                              PreviewObjectType::light});
    source.objects.push_back({"Render Camera", 0, 0, -1,
                              PreviewNodeKind::object,
                              PreviewObjectType::camera});
    source.lights.push_back({PreviewLightType::directional,
                             {0.8F, 0.7F, 0.6F},
                             3.F,
                             {1.F, 2.F, 3.F},
                             {0.F, 0.F, -1.F}});
    source.lights.push_back({PreviewLightType::spot,
                             {0.2F, 0.4F, 0.9F},
                             5.F,
                             {-2.F, 1.F, 4.F},
                             {1.F, 0.F, 0.F},
                             0.9F,
                             0.6F});
    source.cameras.push_back({false,
                              0.75F,
                              2.F,
                              0.1F,
                              250.F,
                              {4.F, 5.F, 6.F},
                              {0.F, 0.F, -1.F},
                              {0.F, 1.F, 0.F}});
    source.cameras.push_back({true,
                              0.9F,
                              4.F,
                              0.25F,
                              100.F,
                              {-3.F, 2.F, 1.F},
                              {1.F, 0.F, 0.F},
                              {0.F, 1.F, 0.F}});

    const auto path =
        std::filesystem::temp_directory_path() / "formwright_camera_light.gltf";
    export_gltf(path, source);
    const auto loaded = import_gltf(path);
    assert(loaded.objects.size() == 5);
    assert(loaded.objects[1].name == "Key Light" &&
           loaded.objects[1].parent == 0);
    assert(loaded.objects[2].name == "Render Camera");
    assert(loaded.objects[3].name == "Light 2" &&
           loaded.objects[4].name == "Camera 2");
    assert(loaded.lights.size() == 2 && loaded.cameras.size() == 2);
    assert(loaded.lights[0].type == PreviewLightType::directional);
    assert(near(loaded.lights[0].intensity, 3.F));
    const float frame_radius = std::sqrt(0.5F);
    assert(near(loaded.lights[0].position.x, (1.F - 0.5F) / frame_radius));
    assert(near(loaded.lights[0].position.y, (2.F - 0.5F) / frame_radius));
    assert(near(loaded.lights[0].direction.z, -1.F));
    assert(loaded.lights[1].type == PreviewLightType::spot);
    assert(near(loaded.lights[1].inner_cos, 0.9F) &&
           near(loaded.lights[1].outer_cos, 0.6F));
    assert(near(loaded.lights[1].direction.x, 1.F));
    assert(!loaded.cameras[0].orthographic &&
           near(loaded.cameras[0].vertical_fov, 0.75F));
    assert(near(loaded.cameras[0].position.z, 6.F / frame_radius) &&
           near(loaded.cameras[0].direction.z, -1.F));
    assert(loaded.cameras[1].orthographic &&
           near(loaded.cameras[1].orthographic_scale, 4.F / frame_radius));
    assert(near(loaded.cameras[1].direction.x, 1.F));
    std::filesystem::remove(path);
}

void test_camera_and_light_export_validation() {
    auto source = export_source();
    source.lights.push_back({PreviewLightType::spot,
                             {1.F, 1.F, 1.F},
                             1.F,
                             {},
                             {0.F, 0.F, -1.F},
                             0.2F,
                             0.8F});
    bool threw = false;
    try {
        export_gltf(std::filesystem::temp_directory_path() /
                        "formwright_bad_spot.gltf",
                    source);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);

    source = export_source();
    source.cameras.push_back({false,
                              0.9F,
                              2.F,
                              0.1F,
                              100.F,
                              {},
                              {0.F, 0.F, -1.F},
                              {0.F, 0.F, -1.F}});
    threw = false;
    try {
        export_gltf(std::filesystem::temp_directory_path() /
                        "formwright_bad_camera.gltf",
                    source);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);
}

} // namespace

// A hierarchy with real node transforms, in units far from the unit volume
// import frames into, an orthographic camera with a non-square frustum, and
// a texture with non-default sampling: everything the round trip must keep.
std::string transformed_document() {
    std::string json = gltf_document();
    json.replace(json.find(R"({"name": "Parent", "children": [1]})"),
                 std::string(R"({"name": "Parent", "children": [1]})").size(),
                 R"({"name": "Parent", "children": [1, 2],
      "translation": [100.0, 0.0, -40.0],
      "rotation": [0.0, 0.70710678, 0.0, 0.70710678],
      "scale": [2.0, 2.0, 2.0]})");
    json.replace(
        json.find(
            R"({"name": "Child", "mesh": 0, "translation": [0.0, 2.0, 0.0]})"),
        std::string(
            R"({"name": "Child", "mesh": 0, "translation": [0.0, 2.0, 0.0]})")
            .size(),
        R"({"name": "Child", "mesh": 0, "translation": [0.0, 3.0, 0.0]},
    {"name": "Cam", "camera": 0, "translation": [0.0, 0.0, 10.0]})");
    json.replace(json.find(R"("textures": [{"source": 0}])"),
                 std::string(R"("textures": [{"source": 0}])").size(),
                 R"("cameras": [{"type": "orthographic", "orthographic":
      {"xmag": 3.0, "ymag": 2.0, "znear": 0.5, "zfar": 50.0}}],
  "samplers": [{"magFilter": 9728, "minFilter": 9987,
                "wrapS": 33071, "wrapT": 33648}],
  "textures": [{"source": 0, "sampler": 0}])");
    return json;
}

struct NodeData {
    std::array<float, 16> local{}, world{};
    std::vector<Vec3> positions;
};

// Every node's local and world matrix, and its mesh's positions, as cgltf
// reads them: an independent check on what export wrote.
std::map<std::string, NodeData> read_nodes(const std::filesystem::path &path) {
    cgltf_options options{};
    cgltf_data *data = nullptr;
    const auto name = path.string();
    if (cgltf_parse_file(&options, name.c_str(), &data) !=
        cgltf_result_success)
        throw std::runtime_error("cgltf could not parse " + name);
    if (cgltf_load_buffers(&options, data, name.c_str()) !=
            cgltf_result_success ||
        cgltf_validate(data) != cgltf_result_success) {
        cgltf_free(data);
        throw std::runtime_error("cgltf rejected " + name);
    }
    std::map<std::string, NodeData> nodes;
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        const auto &node = data->nodes[i];
        auto &out = nodes[node.name ? node.name : ""];
        cgltf_node_transform_local(&node, out.local.data());
        cgltf_node_transform_world(&node, out.world.data());
        if (node.mesh)
            for (cgltf_size a = 0;
                 a < node.mesh->primitives[0].attributes_count; ++a) {
                const auto &attribute = node.mesh->primitives[0].attributes[a];
                if (attribute.type != cgltf_attribute_type_position)
                    continue;
                for (cgltf_size v = 0; v < attribute.data->count; ++v) {
                    float p[3]{};
                    cgltf_accessor_read_float(attribute.data, v, p, 3);
                    out.positions.push_back({p[0], p[1], p[2]});
                }
            }
    }
    cgltf_free(data);
    return nodes;
}

bool same_matrix(const std::array<float, 16> &a,
                 const std::array<float, 16> &b, float tolerance = 1.0e-3F) {
    for (std::size_t i = 0; i < 16; ++i)
        if (std::abs(a[i] - b[i]) > tolerance * std::max(1.F, std::abs(b[i])))
            return false;
    return true;
}

void test_transforms_units_and_samplers_round_trip() {
    const auto source =
        write_temp("formwright_round_trip_source.gltf", transformed_document());
    const auto scene = import_gltf(source);
    // Import still frames the scene into a unit volume for the viewport, so
    // the recorded origin carries the file's far-off placement...
    assert(scene.unit_origin.x > 50.F);
    const auto original = read_nodes(source);
    for (const char *extension : {".gltf", ".glb"}) {
        const auto path = std::filesystem::temp_directory_path() /
                          (std::string("formwright_round_trip") + extension);
        export_gltf(path, scene);
        const auto written = read_nodes(path);
        // ...and export writes the file's own node transforms and units back.
        for (const char *name : {"Parent", "Child", "Cam"}) {
            assert(written.count(name) == 1);
            assert(
                same_matrix(written.at(name).local, original.at(name).local));
            assert(
                same_matrix(written.at(name).world, original.at(name).world));
        }
        // The mesh is written in its own node's space, not baked world space.
        const auto &mesh = written.at("Child").positions;
        const auto &expected = original.at("Child").positions;
        assert(mesh.size() == expected.size());
        for (std::size_t v = 0; v < mesh.size(); ++v)
            assert(std::abs(mesh[v].x - expected[v].x) < 1.0e-4F &&
                   std::abs(mesh[v].y - expected[v].y) < 1.0e-4F &&
                   std::abs(mesh[v].z - expected[v].z) < 1.0e-4F);
        // Re-importing the export lands on the same framed scene.
        const auto again = import_gltf(path);
        assert(std::abs(again.unit_scale - scene.unit_scale) < 1.0e-3F);
        assert(again.vertices.size() == scene.vertices.size());
        for (std::size_t v = 0; v < scene.vertices.size(); ++v)
            assert(std::abs(again.vertices[v].position.y -
                            scene.vertices[v].position.y) < 1.0e-4F);
        assert(again.cameras.size() == 1 && again.cameras[0].orthographic);
        assert(std::abs(again.cameras[0].orthographic_aspect - 1.5F) <
               1.0e-5F);
        assert(!again.textures.empty());
        for (const auto &texture : again.textures)
            assert(
                (texture.sampler == PreviewSampler{33071, 33648, 9728, 9987}));
        std::filesystem::remove(path);
    }
    std::filesystem::remove(source);
}

// The viewport's moves become part of the node transform, and a deleted
// object's children keep their place.
void test_viewport_moves_and_deletions_export() {
    const auto source =
        write_temp("formwright_round_trip_moves.gltf", transformed_document());
    const auto scene = import_gltf(source);
    const auto original = read_nodes(source);
    int child = -1, parent = -1;
    for (std::size_t i = 0; i < scene.objects.size(); ++i) {
        if (scene.objects[i].name == "Child")
            child = static_cast<int>(i);
        if (scene.objects[i].name == "Parent")
            parent = static_cast<int>(i);
    }
    assert(child >= 0 && parent >= 0);
    GltfExportOptions options;
    options.object_models.assign(
        scene.objects.size(),
        {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
    options.object_models[static_cast<std::size_t>(child)][14] =
        0.5F; // +0.5 z, scene units
    const auto path = std::filesystem::temp_directory_path() /
                      "formwright_round_trip_moved.gltf";
    export_gltf(path, scene, options);
    auto written = read_nodes(path);
    auto expected = original.at("Child").world;
    expected[14] += 0.5F * scene.unit_scale; // the move, in the file's units
    assert(same_matrix(written.at("Child").world, expected));
    assert(
        same_matrix(written.at("Parent").world, original.at("Parent").world));

    options = {};
    options.excluded.assign(scene.objects.size(), 0);
    options.excluded[static_cast<std::size_t>(parent)] = 1;
    export_gltf(path, scene, options);
    written = read_nodes(path);
    assert(written.count("Parent") == 0);
    assert(same_matrix(written.at("Child").world, original.at("Child").world));
    assert(same_matrix(written.at("Cam").world, original.at("Cam").world));
    std::filesystem::remove(path);
    std::filesystem::remove(source);
}

// Emission, alpha and the KHR_materials_* lobes survive export and import,
// and a plain material writes none of the extensions.
void test_bsdf_inputs_round_trip() {
    auto source = multi_object_export_source();
    auto &b = source.draws[0].bsdf;
    b.emission_color = {1.F, 0.5F, 0.25F};
    b.emission_strength = 6.F;
    b.alpha = 0.4F;
    b.alpha_mode = AlphaMode::clip;
    b.alpha_cutoff = 0.3F;
    b.transmission = 0.9F;
    b.ior = 1.33F;
    b.coat = 0.5F;
    b.coat_roughness = 0.2F;
    b.sheen = 0.6F;
    b.sheen_tint = {1.F, 0.5F, 0.F};
    b.sheen_roughness = 0.4F;
    b.specular_level = 0.3F;
    b.specular_tint = {1.F, 0.8F, 0.6F};
    source.draws[1].bsdf.alpha_mode = AlphaMode::blend;
    const auto path =
        std::filesystem::temp_directory_path() / "formwright_bsdf.gltf";
    export_gltf(path, source);
    const auto text = read_text(path);
    for (const char *ext :
         {"KHR_materials_transmission", "KHR_materials_ior",
          "KHR_materials_clearcoat", "KHR_materials_sheen",
          "KHR_materials_specular", "KHR_materials_emissive_strength"})
        assert(text.find(ext) != std::string::npos);
    const auto loaded = import_gltf(path);
    const auto near = [](float x, float y) { return std::abs(x - y) < 1e-5F; };
    const auto near3 = [&](Vec3 x, Vec3 y) {
        return near(x.x, y.x) && near(x.y, y.y) && near(x.z, y.z);
    };
    const auto &r = loaded.draws[0].bsdf;
    assert(near3({r.emission_color.x * r.emission_strength,
                  r.emission_color.y * r.emission_strength,
                  r.emission_color.z * r.emission_strength},
                 {6.F, 3.F, 1.5F}));
    assert(near(r.alpha, 0.4F) && r.alpha_mode == AlphaMode::clip &&
           near(r.alpha_cutoff, 0.3F));
    assert(near(r.transmission, 0.9F) && near(r.ior, 1.33F) &&
           near(r.coat, 0.5F) && near(r.coat_roughness, 0.2F));
    assert(near(r.sheen, 0.6F) && near3(r.sheen_tint, {1.F, 0.5F, 0.F}) &&
           near(r.sheen_roughness, 0.4F));
    assert(near(r.specular_level, 0.3F) &&
           near3(r.specular_tint, {1.F, 0.8F, 0.6F}));
    assert(loaded.draws[1].bsdf.alpha_mode == AlphaMode::blend);
    std::filesystem::remove(path);

    // Two draws showing one named material come back sharing it, by name.
    auto shared = multi_object_export_source();
    const auto glaze = make_draw_material(shared, 0, "Glaze");
    assign_material(shared, 1, glaze);
    const auto shared_path =
        std::filesystem::temp_directory_path() / "formwright_shared.gltf";
    export_gltf(shared_path, shared);
    const auto back = import_gltf(shared_path);
    assert(back.materials.size() == 1 && back.materials[0].name == "Glaze" &&
           back.draws[0].material == 0 && back.draws[1].material == 0);
    std::filesystem::remove(shared_path);

    const auto plain =
        std::filesystem::temp_directory_path() / "formwright_plain.gltf";
    export_gltf(plain, export_source());
    assert(read_text(plain).find("KHR_materials") == std::string::npos);
    assert(import_gltf(plain).draws[0].bsdf == BsdfInputs{});
    std::filesystem::remove(plain);
}

int main() {
    test_extension_detection();
    test_export_rejects_wrong_extension();
    test_import();
    test_uv_offset_is_normalized();
    test_uv_tiling_is_preserved_and_reported();
    test_rejects_garbage();
    test_rejects_unsafe_accessor_layout_before_cgltf_validation();
    test_rejects_absurd_declared_buffer_size();
    test_missing_geometry_is_an_error();
    test_export_round_trip();
    test_binary_export_round_trip();
    test_multi_object_export_is_deterministic();
    test_export_rejects_lossy_ownership();
    test_texture_export_round_trip();
    test_occlusion_and_extras_export();
    test_rotated_node_normals_round_trip();
    test_texture_export_rejects_unrepresentable_state();
    test_missing_external_texture_is_reported();
    test_camera_and_light_export_round_trip();
    test_camera_and_light_export_validation();
    test_transforms_units_and_samplers_round_trip();
    test_viewport_moves_and_deletions_export();
    test_bsdf_inputs_round_trip();
    std::puts("gltf import tests passed");
    return 0;
}
