#include "dcc/baking.hpp"
#include "dcc/detail/weld.hpp"
#include "dcc/layer_filter.hpp"
#include "dcc/layer_folders.hpp"
#include "dcc/preview_io.hpp"
#include "dcc/project.hpp"
#include "dcc/scene_bridge.hpp"
#include "dcc/scene_load.hpp"
#include "dcc/texture_paint.hpp"
#include "scratch_path.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
using namespace dcc;
int main() {
    // MSVC reports an escaped exception only as exit 0xC0000409; name it.
    std::set_terminate([] {
        try {
            if (auto e = std::current_exception())
                std::rethrow_exception(e);
        } catch (const std::exception &error) {
            std::fprintf(stderr, "uncaught: %s\n", error.what());
        } catch (...) {
            std::fprintf(stderr, "uncaught non-standard exception\n");
        }
        std::abort();
    });
    static_assert(project_format_migrations.size() == project_format_version);
    for (std::size_t i = 0; i < project_format_migrations.size(); ++i) {
        assert(project_format_migrations[i].version == i + 1U);
        assert(!project_format_migrations[i].change.empty());
    }
    // Minimal fixtures exercise every historical boundary; v4 has its richer
    // six-channel fixture immediately below.
    for (const std::uint32_t version : {1U, 2U, 3U, 5U, 6U, 7U, 8U}) {
        std::vector<std::uint8_t> payload;
        const auto word = [](std::vector<std::uint8_t> &bytes,
                             std::uint64_t value, int count) {
            for (int i = 0; i < count; ++i)
                bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
        };
        const auto u32 = [&](std::uint32_t value) { word(payload, value, 4); };
        const auto state = serialize(Transaction{});
        u32(static_cast<std::uint32_t>(state.size()));
        payload.insert(payload.end(), state.begin(), state.end());
        if (version >= 2U) {
            u32(0);
            u32(0);
            u32(0);
        } // documents, volumes, journal bytes
        if (version >= 3U)
            u32(0); // painted sets
        if (version >= 5U) {
            u32(0);
            u32(0);
        } // seams and seam-source text
        if (version >= 6U)
            u32(0); // preview absent
        auto stored = payload;
        if (version >= 8U) {
            std::vector<std::uint8_t> framed;
            word(framed, 0, 4);
            word(framed, payload.size(), 8);
            word(framed, payload.size(), 4);
            framed.insert(framed.end(), payload.begin(), payload.end());
            stored = std::move(framed);
        }
        std::uint64_t checksum = 1469598103934665603ULL;
        for (const auto byte : stored) {
            checksum ^= byte;
            checksum *= 1099511628211ULL;
        }
        std::vector<std::uint8_t> bytes{'A', 'N', 'D', 'C',
                                        'C', 'P', 'R', 'J'};
        word(bytes, version, 4);
        word(bytes, stored.size(), 8);
        word(bytes, checksum, 8);
        bytes.insert(bytes.end(), stored.begin(), stored.end());
        const auto legacy_path =
            std::filesystem::temp_directory_path() /
            ("formwright_legacy_v" + std::to_string(version) + ".andcc");
        {
            std::ofstream file(legacy_path,
                               std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char *>(bytes.data()),
                       static_cast<std::streamsize>(bytes.size()));
        }
        const auto legacy = load_project(legacy_path);
        assert(legacy.source_version == version &&
               legacy.project.scene.objects().empty());
        std::filesystem::remove(legacy_path);
    }
    // A real six-channel v4 package remains readable after adding subsurface.
    {
        std::vector<std::uint8_t> payload;
        const auto word = [](std::vector<std::uint8_t> &bytes,
                             std::uint64_t value, int count) {
            for (int i = 0; i < count; ++i)
                bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
        };
        const auto u32 = [&](std::uint32_t value) { word(payload, value, 4); };
        const auto text = [&](const std::string &value) {
            u32(static_cast<std::uint32_t>(value.size()));
            payload.insert(payload.end(), value.begin(), value.end());
        };
        text(serialize(Transaction{}));
        u32(0);
        u32(0);
        u32(0); // documents, volumes, journal
        u32(1);
        text("Cube");
        u32(1);
        u32(1); // one 1x1 painted layer
        text("Base");
        u32(1);
        u32(std::bit_cast<std::uint32_t>(1.F));
        u32(0);
        for (int channel = 0; channel < 6; ++channel) {
            u32(1);
            u32(1);
            u32(1);
            u32(4);
            payload.insert(payload.end(), {42, 42, 42, 255});
        }
        std::uint64_t checksum = 1469598103934665603ULL;
        for (auto byte : payload) {
            checksum ^= byte;
            checksum *= 1099511628211ULL;
        }
        std::vector<std::uint8_t> bytes{'A', 'N', 'D', 'C',
                                        'C', 'P', 'R', 'J'};
        word(bytes, 4, 4);
        word(bytes, payload.size(), 8);
        word(bytes, checksum, 8);
        bytes.insert(bytes.end(), payload.begin(), payload.end());
        const auto legacy_path = std::filesystem::temp_directory_path() /
                                 "formwright_legacy_paint_v4.andcc";
        {
            std::ofstream file(legacy_path,
                               std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char *>(bytes.data()),
                       static_cast<std::streamsize>(bytes.size()));
        }
        const auto legacy = load_project(legacy_path);
        const auto &channels =
            legacy.project.painted.front().layers.front().channels;
        assert(legacy.source_version == 4 && channels[5].authored &&
               channels[5].rgba[0] == 42);
        assert(channels[6].width == 1 && !channels[6].authored &&
               channels[6].rgba == std::vector<std::uint8_t>(4, 0));
        std::filesystem::remove(legacy_path);
    }
    const std::array<std::uint8_t, 3> address_bytes{1, 2, 3};
    const auto address = content_address(address_bytes);
    assert(address.starts_with("fnv64:") && address.size() == 22U);
    assert(content_address(address_bytes) == address);
    // Blob addresses and references are validated independently. Use a tiny
    // raw v9 frame so each layer can be corrupted without involving
    // decompression.
    {
        const auto path = std::filesystem::temp_directory_path() /
                          "formwright_blob_validation.andcc";
        std::error_code cleanup;
        std::filesystem::remove(path, cleanup);
        std::filesystem::remove(path.string() + ".bak", cleanup);
        save_project_atomic(path, Project{});
        std::ifstream file(path, std::ios::binary);
        std::vector<std::uint8_t> original{
            std::istreambuf_iterator<char>(file), {}};
        file.close();
        const auto read_u32 = [](const std::vector<std::uint8_t> &bytes,
                                 std::size_t at) {
            std::uint32_t value{};
            for (int i = 0; i < 4; ++i)
                value |= static_cast<std::uint32_t>(
                             bytes[at + static_cast<std::size_t>(i)])
                         << (i * 8);
            return value;
        };
        const auto checksum = [](std::vector<std::uint8_t> &bytes) {
            std::uint64_t value = 1469598103934665603ULL;
            for (std::size_t i = 28; i < bytes.size(); ++i) {
                value ^= bytes[i];
                value *= 1099511628211ULL;
            }
            for (int i = 0; i < 8; ++i)
                bytes[20U + static_cast<std::size_t>(i)] =
                    static_cast<std::uint8_t>(value >> (i * 8));
        };
        const auto rejected = [&](const std::vector<std::uint8_t> &bytes,
                                  const std::string &name) {
            const auto corrupt = std::filesystem::temp_directory_path() / name;
            {
                std::ofstream out(corrupt, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char *>(bytes.data()),
                          static_cast<std::streamsize>(bytes.size()));
            }
            bool threw = false;
            try {
                (void)load_project(corrupt);
            } catch (const std::exception &) {
                threw = true;
            }
            std::filesystem::remove(corrupt);
            return threw;
        };
        assert(read_u32(original, 28) == 0U); // raw compression frame
        const std::size_t payload = 44U;
        assert(read_u32(original, payload) == 1U); // the shared empty blob
        const std::size_t table_address = payload + 8U;
        auto mismatch = original;
        mismatch[table_address] ^= 1U;
        checksum(mismatch);
        assert(rejected(mismatch, "formwright_blob_mismatch.andcc"));

        std::size_t cursor = payload + 4U;
        const auto address_size = read_u32(original, cursor);
        cursor += 4U + address_size;
        const auto blob_size = read_u32(original, cursor);
        cursor += 4U + blob_size;
        assert(read_u32(original, cursor) == 0U);
        cursor += 4U; // v11 mesh count
        const auto scene_size = read_u32(original, cursor);
        cursor += 4U + scene_size;
        cursor += 8U; // zero material-document and volume counts
        const auto journal_address_size = read_u32(original, cursor);
        cursor += 4U;
        assert(journal_address_size == 22U);
        auto missing = original;
        missing[cursor] ^= 1U;
        checksum(missing);
        assert(rejected(missing, "formwright_blob_missing.andcc"));
        std::filesystem::remove(path);
    }
    // v11 stores mesh geometry as binary blobs; it must come back bit-exact.
    {
        Project meshed;
        meshed.world = ProjectWorld{2, "sky.hdr", 1.5F, 90.F, true};
        meshed.outliner_expanded = std::vector<std::uint64_t>{77, 4};
        {
            PaintedTextureSet shared{"Low", 4, {}, {"High", "Kiln"}, "Sculpt"};
            PaintedLayer layer;
            layer.name = "Fill";
            for (auto &ch : layer.channels)
                ch = {1, 1, {10, 20, 30, 255}, true};
            // v41: per-channel on/off and influence.
            layer.channel_on[1] = false;
            layer.influence[2] = 0.25F;
            // v42: blocks this build knows nothing about come back as written.
            meshed.extensions["future.thing"] = {1, 2, 3};
            meshed.extensions["future.empty"] = {};
            shared.layers.push_back(layer);
            // The "paint.seed" block: a Game-Ready Copy's Base seed.
            for (std::uint8_t c = 0; c < 7; ++c)
                shared.seed.push_back(
                    {2, 2, std::vector<std::uint8_t>(16, c), false});
            meshed.painted.push_back(shared);
        }
        Transaction create;
        Mesh mesh{MeshId{7},
                  "Tri",
                  {{{0.F, 0.F, 0.F}, {0.F, 0.F, 1.F}},
                   {{1.F, 0.F, 0.F}, {0.F, 0.F, 1.F}},
                   {{0.F, 1.5F, 0.F}, {0.F, 0.F, 1.F}}},
                  {0, 1, 2}};
        create.commands.emplace_back(CreateMesh{mesh});
        assert(!meshed.scene.apply(create));
        const auto path = std::filesystem::temp_directory_path() /
                          "formwright_mesh_blobs.andcc";
        save_project_atomic(path, meshed);
        const auto loaded = load_project(path);
        const auto found = loaded.project.scene.meshes().find(MeshId{7});
        assert(found != loaded.project.scene.meshes().end());
        assert(found->second.name == "Tri" &&
               found->second.vertices == mesh.vertices &&
               found->second.indices == mesh.indices);
        assert(loaded.project.painted.size() == 1 &&
               loaded.project.painted[0].shared ==
                   std::vector<std::string>({"High", "Kiln"}) &&
               loaded.project.painted[0].bake_source == "Sculpt");
        assert(loaded.project.painted[0].seed.size() == 7 &&
               loaded.project.painted[0].seed[6].width == 2 &&
               loaded.project.painted[0].seed[6].rgba ==
                   std::vector<std::uint8_t>(16, 6));
        assert(loaded.project.outliner_expanded ==
               (std::vector<std::uint64_t>{77, 4}));
        {
            const auto constant =
                composite_painted_channel(loaded.project.painted[0], 0);
            assert(constant.width == 1 && constant.rgba[0] == 10 &&
                   constant.rgba[3] == 255);
        }
        {
            const auto &l = loaded.project.painted[0].layers[0];
            assert(loaded.project.extensions.size() == 2 &&
                   loaded.project.extensions.at("future.thing") ==
                       (std::vector<std::uint8_t>{1, 2, 3}) &&
                   loaded.project.extensions.at("future.empty").empty());
            assert(!l.channel_on[1] && l.channel_on[2] &&
                   l.influence[2] == 0.25F && l.influence[0] == 1.F);
            // Off: the channel gets nothing from the layer.
            assert(composite_painted_channel(loaded.project.painted[0], 1)
                       .rgba[3] == 0);
            // A quarter: a quarter of the coverage.
            const auto quarter =
                composite_painted_channel(loaded.project.painted[0], 2);
            assert(quarter.rgba[3] >= 62 && quarter.rgba[3] <= 66);
        }
        assert(loaded.project.world && loaded.project.world->source == 2 &&
               loaded.project.world->hdri == "sky.hdr" &&
               loaded.project.world->strength == 1.5F &&
               loaded.project.world->rotation == 90.F &&
               loaded.project.world->background);
        std::filesystem::remove(path);
    }
    // v15: a payload past one 64 MiB chunk is stored as independent zstd
    // chunks, the frame that lets a project pass zlib's 2 GiB int limit.
    {
        Project big;
        PaintedTextureSet set;
        set.object = "Big";
        set.resolution = 4096;
        PaintedLayer layer;
        layer.name = "Paint";
        for (auto &ch : layer.channels)
            ch = {1, 1, {0, 0, 0, 0}, false};
        for (std::size_t c = 0; c < 2; ++c) {
            auto &ch = layer.channels[c];
            ch.width = 4096;
            ch.height = 4096;
            ch.authored = true;
            ch.rgba.resize(4096U * 4096U * 4U);
            std::uint32_t x = 0x9E3779B9U + static_cast<std::uint32_t>(c);
            for (std::size_t i = 0; i < ch.rgba.size(); ++i) {
                x ^= x << 13;
                x ^= x >> 17;
                x ^= x << 5;
                ch.rgba[i] = static_cast<std::uint8_t>((x & 7U) + (i & 0xF0U));
            }
        }
        set.layers.push_back(layer);
        big.painted.push_back(set);
        const auto path =
            std::filesystem::temp_directory_path() / "formwright_chunked.andcc";
        save_project_atomic(path, big);
        {
            std::ifstream file(path, std::ios::binary);
            std::array<std::uint8_t, 32> head{};
            file.read(reinterpret_cast<char *>(head.data()), 32);
            assert(head[28] == 3U && head[8] == project_format_version);
        }
        const auto loaded = load_project(path);
        assert(loaded.project.painted.size() == 1 &&
               loaded.project.painted[0].layers.size() == 1);
        for (std::size_t c = 0; c < 2; ++c)
            assert(loaded.project.painted[0].layers[0].channels[c].rgba ==
                   layer.channels[c].rgba);
        std::filesystem::remove(path);
        std::filesystem::remove(path.string() + ".bak");
    }
    // Fourteen identical, intentionally incompressible channel payloads occupy
    // one blob. DEFLATE's 32 KiB window cannot manufacture this reduction for
    // a repeated 64 KiB random block, so the on-disk ratio measures
    // deduplication.
    {
        Project repeated;
        PaintedTextureSet set;
        set.object = "Repeated";
        set.resolution = 128;
        std::vector<std::uint8_t> pixels(128U * 128U * 4U);
        std::uint32_t state = 0x12345678U;
        for (auto &byte : pixels) {
            state = state * 1664525U + 1013904223U;
            byte = static_cast<std::uint8_t>(state >> 24U);
        }
        for (int layer_index = 0; layer_index < 2; ++layer_index) {
            PaintedLayer layer;
            layer.name = "Layer " + std::to_string(layer_index);
            for (auto &channel : layer.channels) {
                channel.width = 128;
                channel.height = 128;
                channel.authored = true;
                channel.rgba = pixels;
            }
            set.layers.push_back(std::move(layer));
        }
        repeated.painted.push_back(std::move(set));
        const auto first =
            std::filesystem::temp_directory_path() / "formwright_dedupe_a.andcc";
        const auto second =
            std::filesystem::temp_directory_path() / "formwright_dedupe_b.andcc";
        std::error_code cleanup;
        std::filesystem::remove(first, cleanup);
        std::filesystem::remove(first.string() + ".bak", cleanup);
        std::filesystem::remove(second, cleanup);
        std::filesystem::remove(second.string() + ".bak", cleanup);
        save_project_atomic(first, repeated);
        save_project_atomic(second, repeated);
        std::vector<std::uint8_t> bytes_a;
        std::vector<std::uint8_t> bytes_b;
        {
            std::ifstream a(first, std::ios::binary),
                b(second, std::ios::binary);
            bytes_a.assign(std::istreambuf_iterator<char>(a), {});
            bytes_b.assign(std::istreambuf_iterator<char>(b), {});
        }
        assert(bytes_a == bytes_b);
        const auto naive = 2U * painted_channel_count * pixels.size();
        assert(bytes_a.size() < naive / 5U);
        {
            const auto loaded = load_project(first);
            assert(loaded.project.painted.front().layers[1].channels[6].rgba ==
                   pixels);
        }
        std::error_code remove_error;
        std::filesystem::remove(first, remove_error);
        assert(!remove_error);
        std::filesystem::remove(second, remove_error);
        assert(!remove_error);
    }
    PbrMaterialDocument d(16, 16);
    auto group = d.add_group("surface");
    auto layer = d.add_layer("paint", group);
    PaintStroke stroke{layer,
                       PbrChannel::base_color,
                       {3, 1, 1, .5F, BrushShape::circle},
                       {1, 0, 0, 1},
                       {{.99F, .5F, 1}, {.01F, .5F, .5F}}};
    auto result = paint_stroke(d, stroke);
    assert(result.dabs >= 2);
    auto color = d.composite(PbrChannel::base_color);
    assert(color[(8U * 16U) * 4U] > 0.8F);
    auto &l = d.layers().back();
    l.visible[static_cast<std::size_t>(PbrChannel::base_color)] = false;
    assert(d.composite(PbrChannel::base_color)[0] == 0.8F);
    l.visible.fill(true);
    // Two quads sharing the 3D edge x=0, unwrapped into islands half the atlas
    // apart in u. At 64 texels the cut is a pure 32-texel translation, so a
    // mirrored texel and its source can be compared for exact equality rather
    // than for "close enough", which is what pins the transform down.
    const std::vector<SeamVertex> seam_verts{
        {{-1.F, 0.F, 0.F}, 0.00F, 0.25F}, {{0.F, 0.F, 0.F}, 0.25F, 0.25F},
        {{0.F, 1.F, 0.F}, 0.25F, 0.75F},  {{-1.F, 1.F, 0.F}, 0.00F, 0.75F},
        {{0.F, 0.F, 0.F}, 0.75F, 0.25F},  {{1.F, 0.F, 0.F}, 1.00F, 0.25F},
        {{1.F, 1.F, 0.F}, 1.00F, 0.75F},  {{0.F, 1.F, 0.F}, 0.75F, 0.75F}};
    const std::vector<std::uint32_t> seam_idx{0, 1, 2, 0, 2, 3,
                                              4, 5, 6, 4, 6, 7};
    const auto seams = build_uv_seam_map(seam_verts, seam_idx);
    assert(seams.edges.size() ==
           1); // only the shared edge; each quad's diagonal stays continuous
    assert((seams.edges.front().p0 == Vec3{0.F, 0.F, 0.F} &&
            seams.edges.front().p1 ==
                Vec3{0.F, 1.F, 0.F})); // the cut's 3D run, for a GPU skirt
    const auto seam_channel = static_cast<std::size_t>(PbrChannel::base_color);
    auto seam_paint = [&](const UvSeamMap *map) {
        PbrMaterialDocument doc(64, 64);
        const auto id = doc.add_layer("paint");
        // Centre 2 texels inside island A's border so the footprint spills
        // over it.
        const PaintStroke st{id,
                             PbrChannel::base_color,
                             {6.F, .5F, 1.F, .2F, BrushShape::circle},
                             {1.F, 0.F, 0.F, 1.F},
                             {{14.F / 64.F, 0.5F, 1.F}}};
        const auto res =
            map ? paint_stroke(doc, st, *map) : paint_stroke(doc, st);
        return std::pair<PbrMaterialDocument, PaintResult>{std::move(doc),
                                                           res};
    };
    auto seam_texel = [&](const PbrMaterialDocument &doc, std::uint32_t x,
                          std::uint32_t y) {
        const auto &pix = doc.layers().front().pixels[seam_channel];
        const auto o = (static_cast<std::size_t>(y) * 64U + x) * 4U;
        return std::array<float, 4>{pix[o], pix[o + 1], pix[o + 2],
                                    pix[o + 3]};
    };
    auto [seam_off, seam_off_res] = seam_paint(nullptr);
    auto [seam_on, seam_on_res] = seam_paint(&seams);
    assert(seam_texel(seam_off, 49, 32)[3] == 0.F &&
           seam_texel(seam_off, 51, 32)[3] ==
               0.F); // the cut leaves a bare strip
    assert(seam_texel(seam_on, 49, 32) ==
           seam_texel(seam_on, 17, 32)); // mated texels, exactly
    assert(seam_texel(seam_on, 51, 32) ==
           seam_texel(seam_on, 19, 32)); // including inside the falloff
    assert(seam_texel(seam_on, 51, 32)[3] > 0.F &&
           seam_texel(seam_on, 51, 32)[3] < 1.F);
    assert(seam_on_res.dabs == seam_off_res.dabs);
    assert(seam_on_res.dirty.x + seam_on_res.dirty.width >
           51U); // dirty reports the mirrored texels
    assert(seam_off_res.dirty.x + seam_off_res.dirty.width <= 49U);
    auto [seam_again, seam_again_res] = seam_paint(&seams);
    (void)seam_again_res;
    assert(seam_again.layers().front().pixels[seam_channel] ==
           seam_on.layers().front().pixels[seam_channel]);
    // A stroke that never reaches a seam must come out byte-identical to the
    // seam-free reference: seam awareness is opt-in, not a change of
    // behaviour.
    PbrMaterialDocument far_plain(64, 64), far_seam(64, 64);
    const PaintStroke far_a{far_plain.add_layer("paint"),
                            PbrChannel::base_color,
                            {6.F, .5F, 1.F, .2F, BrushShape::circle},
                            {0.F, 1.F, 0.F, 1.F},
                            {{.05F, .05F, 1.F}, {.08F, .06F, .8F}}};
    PaintStroke far_b = far_a;
    far_b.layer = far_seam.add_layer("paint");
    const auto far_a_res = paint_stroke(far_plain, far_a);
    const auto far_b_res = paint_stroke(far_seam, far_b, seams);
    assert(far_plain.layers().front().pixels[seam_channel] ==
           far_seam.layers().front().pixels[seam_channel]);
    assert(far_a_res.dirty == far_b_res.dirty &&
           far_a_res.dabs == far_b_res.dabs);
    // The default cube unwraps into a 3x2 atlas, so all twelve of its edges
    // cut.
    const auto cube_preview = make_cube_preview();
    std::vector<SeamVertex> cube_seam_verts;
    cube_seam_verts.reserve(cube_preview.vertices.size());
    for (const auto &pv : cube_preview.vertices)
        cube_seam_verts.push_back({pv.position, pv.u, pv.v});
    assert(build_uv_seam_map(cube_seam_verts, cube_preview.indices)
               .edges.size() == 12);
    std::vector<SeamVertex> no_uv{{{0.F, 0.F, 0.F}, 0.F, 0.F},
                                  {{1.F, 0.F, 0.F}, 0.F, 0.F},
                                  {{1.F, 1.F, 0.F}, 0.F, 0.F},
                                  {{0.F, 1.F, 0.F}, 0.F, 0.F}};
    const std::array<std::uint32_t, 6> no_uv_indices{0, 1, 2, 0, 2, 3};
    assert(unwrap_planar_uvs(no_uv, no_uv_indices) == 2);
    assert(no_uv[0].u == 0.F && no_uv[0].v == 0.F && no_uv[2].u == 1.F &&
           no_uv[2].v == 1.F);
    // The same cut with island B rotated a quarter turn and scaled to 0.8,
    // which is the case a translation-only fixture cannot catch: it pins the
    // rotation sense and, because the mated island's interior faces the other
    // way, the interior flip that decides which half of the mirrored dab
    // survives.
    std::vector<SeamVertex> skew_verts = seam_verts;
    skew_verts[4] = {{0.F, 0.F, 0.F}, 0.5F, 0.9F};
    skew_verts[5] = {{1.F, 0.F, 0.F}, 0.5F, 0.5F};
    skew_verts[6] = {{1.F, 1.F, 0.F}, 0.9F, 0.5F};
    skew_verts[7] = {{0.F, 1.F, 0.F}, 0.9F, 0.9F};
    const auto skew_seams = build_uv_seam_map(skew_verts, seam_idx);
    assert(skew_seams.edges.size() == 1);
    PbrMaterialDocument skew(64, 64);
    const PaintStroke skew_stroke{skew.add_layer("paint"),
                                  PbrChannel::base_color,
                                  {6.F, .5F, 1.F, .2F, BrushShape::circle},
                                  {1.F, 0.F, 0.F, 1.F},
                                  {{14.F / 64.F, 0.5F, 1.F}}};
    const auto skew_res = paint_stroke(skew, skew_stroke, skew_seams);
    (void)skew_res;
    auto skew_alpha = [&](std::uint32_t x, std::uint32_t y) {
        return skew.layers()
            .front()
            .pixels[seam_channel]
                   [(static_cast<std::size_t>(y) * 64U + x) * 4U + 3U];
    };
    assert(skew_alpha(45, 56) > 0.6F &&
           skew_alpha(45, 56) < 0.72F); // just inside B, in the falloff
    assert(skew_alpha(45, 60) ==
           0.F); // past B's border by more than the gutter
    assert(skew_alpha(45, 40) == 0.F); // deep inside B, out of the dab's reach
    // A quad with no cut in it yields no seams at all, so the seam overload is
    // free on a continuous unwrap rather than merely harmless.
    assert(build_uv_seam_map(std::span{seam_verts}.first(4),
                             std::span{seam_idx}.first(6))
               .empty());
    // Island borders, which is the set a GPU skirt needs and the seam map does
    // not give: the seam map reports paired cuts only, so it is silent about
    // an open mesh boundary and says nothing about the interior edges that
    // must NOT move.
    const auto border = build_uv_island_border(seam_verts, seam_idx);
    assert(border.size() ==
           8); // four sides per quad; neither quad's diagonal leaks in
    for (const auto &e : border)
        assert(e.e0[0] == e.e1[0] ||
               e.e0[1] == e.e1[1]); // every quad side is axis-aligned, the
                                    // excluded diagonals are not
    // An uncut quad has no seam at all yet still has four island borders: a
    // mesh boundary drops the same half-texel band a seam does.
    assert(build_uv_island_border(std::span{seam_verts}.first(4),
                                  std::span{seam_idx}.first(6))
               .size() == 4);
    // The outward normal is -interior * perp_left(e1-e0). On island A's side
    // of the cut it has to point away from the island, at increasing u.
    std::size_t cut_sides = 0;
    for (const auto &e : border) {
        if (e.e0[0] != 0.25F || e.e1[0] != 0.25F)
            continue;
        ++cut_sides;
        const float dx = e.e1[0] - e.e0[0], dy = e.e1[1] - e.e0[1];
        assert(-e.interior * -dy > 0.F && -e.interior * dx == 0.F);
    }
    assert(cut_sides == 1);
    // Twelve cuts, twenty-four borders: every cube edge is a border on both of
    // the faces that meet there, and no face diagonal is.
    const auto cube_border =
        build_uv_island_border(cube_seam_verts, cube_preview.indices);
    assert(cube_border.size() == 24);
    // Independent check of the outward convention, not a restatement of it:
    // each cube face owns one inset cell of the 3x2 atlas, so an outward
    // normal has to point away from the centre of whichever cell its edge sits
    // in.
    for (const auto &e : cube_border) {
        const float mu = (e.e0[0] + e.e1[0]) * .5F,
                    mv = (e.e0[1] + e.e1[1]) * .5F;
        const float cu = (std::floor(mu * 3.F) + .5F) / 3.F,
                    cv = (std::floor(mv * 2.F) + .5F) / 2.F;
        const float dx = e.e1[0] - e.e0[0], dy = e.e1[1] - e.e0[1];
        const float nx = e.interior * dy, ny = -e.interior * dx;
        assert(nx * (mu - cu) + ny * (mv - cv) > 0.F);
    }
    // The layout view of the same derivation. A border is a seam when the
    // surface still joins across it in 3D and only the unwrap cut it, and an
    // open boundary when the mesh ends there -- the two look identical in UV
    // and mean opposite things to someone about to paint, so the distinction
    // is the whole point of reporting it.
    const auto layout = build_uv_island_layout(seam_verts, seam_idx);
    assert(layout.edges.size() ==
           build_uv_island_border(seam_verts, seam_idx).size());
    assert(layout.islands == 2 && layout.textured_triangles == 4);
    assert(layout.triangle_islands.size() == 4 &&
           layout.triangle_islands[0] == 0 && layout.triangle_islands[2] == 1);
    std::size_t seam_borders = 0;
    for (const auto &e : layout.edges) {
        if (!e.seam)
            continue;
        ++seam_borders;
        // Both sides of the one cut, and nothing else: the shared 3D edge runs
        // up x=0, which lands at u=0.25 on island A and u=0.75 on island B.
        assert((e.e0[0] == 0.25F && e.e1[0] == 0.25F) ||
               (e.e0[0] == 0.75F && e.e1[0] == 0.75F));
    }
    assert(seam_borders ==
           2); // the other six borders are where the quads simply end
    // Islands are the connected components, and each cut side belongs to its
    // own.
    for (const auto &e : layout.edges)
        assert(e.island == (e.e0[0] > 0.5F || e.e1[0] > 0.5F ? 1U : 0U));
    // One quad on its own: every border is an open boundary, because there is
    // no second triangle behind any of them. A seam count that merely echoed
    // "is this a border" would get this wrong.
    const auto lone = build_uv_island_layout(std::span{seam_verts}.first(4),
                                             std::span{seam_idx}.first(6));
    assert(lone.islands == 1 && lone.edges.size() == 4);
    for (const auto &e : lone.edges)
        assert(!e.seam);
    // The closed cube is the opposite extreme: every one of its twenty-four
    // borders is a cut, and it has no open boundary anywhere.
    const auto cube_layout =
        build_uv_island_layout(cube_seam_verts, cube_preview.indices);
    assert(cube_layout.islands == 6 && cube_layout.textured_triangles == 12);
    for (const auto &e : cube_layout.edges)
        assert(e.seam);
    assert(cube_layout.edges.size() == 24);
    // Callers pass the whole scene's vertices with one object's indices. The
    // other objects' vertices -- here 200k sculpt vertices with coincident
    // UVs, which weld quadratically -- must neither slow the layout down nor
    // change it.
    {
        const std::size_t junk = 200000;
        std::vector<SeamVertex> scene(
            junk, SeamVertex{{0.5F, 0.5F, 0.5F}, 0.F, 0.F});
        scene.insert(scene.end(), cube_seam_verts.begin(),
                     cube_seam_verts.end());
        std::vector<std::uint32_t> shifted;
        for (auto i : cube_preview.indices)
            shifted.push_back(static_cast<std::uint32_t>(i + junk));
        const auto in_scene = build_uv_island_layout(scene, shifted);
        assert(in_scene.islands == cube_layout.islands &&
               in_scene.textured_triangles == cube_layout.textured_triangles &&
               in_scene.triangle_islands == cube_layout.triangle_islands &&
               in_scene.edges.size() == cube_layout.edges.size());
        for (std::size_t k = 0; k < in_scene.edges.size(); ++k) {
            const auto &a = in_scene.edges[k], &b = cube_layout.edges[k];
            assert(a.e0 == b.e0 && a.e1 == b.e1 && a.island == b.island &&
                   a.seam == b.seam && a.interior == b.interior);
        }
    }
    // A mesh with no unwrap at all -- an OBJ with no `vt` -- collapses every
    // triangle onto one UV point. That is not "one island with no seams", and
    // a caller has to be able to tell the difference before it draws an atlas.
    {
        std::vector<SeamVertex> flat = cube_seam_verts;
        for (auto &v : flat) {
            v.u = 0.F;
            v.v = 0.F;
        }
        const auto none = build_uv_island_layout(flat, cube_preview.indices);
        assert(none.textured_triangles == 0 && none.islands == 0 &&
               none.edges.empty());
    }
    auto mesh = make_cube_mesh(MeshId{1});
    constexpr BakeMap maps[] = {BakeMap::normal, BakeMap::ambient_occlusion,
                                BakeMap::curvature, BakeMap::position,
                                BakeMap::thickness};
    auto baked = bake_mesh_maps(mesh, {16, 16}, maps);
    assert(baked.size() == 5);
    for (auto &[kind, pixels] : baked) {
        (void)kind;
        assert(pixels.size() == 16U * 16U * 4U);
    }
    apply_bake_as_layer(d, layer, PbrChannel::normal,
                        baked.at(BakeMap::normal));
    Project p;
    assert(!p.scene.apply(
        {{CreateMesh{mesh}, CreateMaterial{{MaterialId{2}, "PBR"}}}}));
    p.material_documents.emplace(MaterialId{2}, d);
    p.volumes["fnv64:volume"] = {1, 2, 3};
    p.journal = {4, 5};
    p.preview_scene = make_cube_preview();
    p.preview_scene->objects.front().name = "Renamed Cube";
    p.preview_scene->objects.front().persistent_id = 77;
    p.preview_scene->objects.push_back(
        {"Key Light", 0, 0, -1, PreviewNodeKind::object,
         PreviewObjectType::light, false, false});
    p.preview_scene->objects.push_back(
        {"Camera", 0, 0, -1, PreviewNodeKind::object,
         PreviewObjectType::camera, false, false});
    p.preview_scene->objects[0].sibling_order = 2;
    p.preview_scene->objects[1].sibling_order = 0;
    p.preview_scene->objects[2].sibling_order = 1;
    p.preview_scene->lights.push_back({PreviewLightType::point,
                                       {1.F, 0.5F, 0.25F},
                                       42.F,
                                       {1.F, 2.F, 3.F},
                                       {0.F, -1.F, 0.F},
                                       1.F,
                                       0.F});
    p.preview_scene->cameras.push_back({false, 0.9F, 2.F, 0.1F, 500.F});
    p.preview_scene->cameras.back().position = {6.F, 7.F, 8.F};
    p.preview_scene->cameras.back().direction = {0.F, 0.F, -1.F};
    p.preview_scene->cameras.back().up = {0.F, 1.F, 0.F};
    // Format 19: what an interchange round trip needs.
    p.preview_scene->objects.front().rest[13] = 2.5F;
    p.preview_scene->unit_scale = 3.F;
    p.preview_scene->unit_origin = {1.F, -2.F, 0.5F};
    p.preview_scene->cameras.back().orthographic_aspect = 1.25F;
    // Format 29: depth of field.
    p.preview_scene->cameras.back().dof = true;
    p.preview_scene->cameras.back().fstop = 1.4F;
    p.preview_scene->cameras.back().focus_distance = 3.25F;
    // Format 37: the aperture's shape and a focus object.
    p.preview_scene->cameras.back().aperture_blades = 7;
    p.preview_scene->cameras.back().aperture_rotation = 0.5F;
    p.preview_scene->cameras.back().aperture_ratio = 1.75F;
    p.preview_scene->cameras.back().focus_object = 0;
    p.preview_scene->textures.push_back(
        {1, 1, std::vector<std::uint8_t>(4, 9)});
    p.preview_scene->textures.back().sampler = {33071, 10497, 9729, 9985};
    // Format 20: a sculpt's face sets and hidden triangles, per draw.
    {
        auto &draw = p.preview_scene->draws.front();
        draw.face_sets.assign(draw.index_count / 3, 0U);
        draw.face_sets.front() = 3;
        draw.face_sets.back() = 0x3FFFFFFFU;
        draw.hidden.assign(draw.index_count / 3, 0U);
        draw.hidden[1] = 1;
        // Format 28: the triangles sculpted by hand.
        draw.hand.assign(draw.index_count / 3, 0U);
        draw.hand.back() = 1;
        // Format 30: the Principled BSDF's other inputs.
        draw.bsdf.emission_color = {1.F, 0.5F, 0.25F};
        draw.bsdf.emission_strength = 7.F;
        draw.bsdf.alpha = 0.3F;
        draw.bsdf.alpha_mode = AlphaMode::clip;
        draw.bsdf.transmission = 0.8F;
        draw.bsdf.ior = 1.6F;
        draw.bsdf.coat = 0.25F;
        draw.bsdf.sheen = 0.5F;
        draw.bsdf.sheen_tint = {0.1F, 0.2F, 0.3F};
        draw.bsdf.specular_level = 0.75F;
        // Format 37: emission sampling.
        draw.bsdf.emission_sampling = EmissionSampling::back;
        // Format 36: a material volume, without a surface.
        draw.volume.density = 2.5F;
        draw.volume.color = {0.9F, 0.8F, 0.7F};
        draw.volume.absorption_color = {0.1F, 0.2F, 0.3F};
        draw.volume.anisotropy = -0.4F;
        draw.volume.emission_color = {1.F, 0.5F, 0.F};
        draw.volume.emission_strength = 0.25F;
        draw.volume.surface = false;
    }
    // Format 31: named materials.
    (void)make_draw_material(*p.preview_scene, 0, "Glaze");
    // Format 32: an area light, and a point light's radius.
    p.preview_scene->lights.back().radius = 0.125F;
    {
        PreviewLight area;
        area.type = PreviewLightType::area;
        area.shape = AreaShape::ellipse;
        area.size = 2.5F;
        area.size_y = 0.75F;
        area.axis = {0.F, 0.F, 1.F};
        area.angle = 0.01F;
        p.preview_scene->lights.push_back(area);
    }
    p.seam_source = "test-source";
    p.seams.push_back({{0.F, 1.F, 2.F}, {3.F, 4.F, 5.F}});
    // Painted GPU channel stacks round-trip in the same package: a session's
    // work has to survive a restart rather than vanish with the process.
    PaintedTextureSet painted;
    painted.object = "Cube";
    painted.resolution = 4;
    PaintedLayer base;
    base.name = "Base";
    base.opacity = 0.75F;
    base.blend = LayerBlend::multiply;
    base.visible = false;
    for (std::size_t c = 0; c < painted_channel_count; ++c) {
        auto &ch = base.channels[c];
        ch.width = 4;
        ch.height = 4;
        ch.rgba.assign(4U * 4U * 4U, static_cast<std::uint8_t>(c * 7 + 1));
    }
    // The subchannels ride in the "paint.subchannels" extension block.
    base.channels[8].authored = true;
    base.channel_on[7] = false;
    base.influence[9] = 0.25F;
    painted.layers.push_back(std::move(base));
    p.painted.push_back(std::move(painted));
    auto path =
        std::filesystem::temp_directory_path() / "formwright_project_test.andcc";
    auto backup = path;
    backup += ".bak";
    std::error_code ec;
    std::filesystem::remove(path, ec);
    std::filesystem::remove(backup, ec);
    save_project_atomic(path, p);
    auto loaded = load_project(path);
    assert(!loaded.recovered_from_backup &&
           loaded.project.scene.meshes().size() == 1 &&
           loaded.project.material_documents.size() == 1 &&
           loaded.project.volumes.begin()->second.size() == 3);
    {
        const auto &round = *loaded.project.preview_scene;
        assert(round.objects.front().rest ==
               p.preview_scene->objects.front().rest);
        assert(round.unit_scale == 3.F &&
               round.unit_origin == (Vec3{1.F, -2.F, 0.5F}));
        assert(round.cameras.back().orthographic_aspect == 1.25F);
        assert(round.lights.size() == 3 && round.lights[1].radius == 0.125F);
        assert(round.lights.back().type == PreviewLightType::area &&
               round.lights.back().shape == AreaShape::ellipse &&
               round.lights.back().size == 2.5F &&
               round.lights.back().size_y == 0.75F &&
               round.lights.back().axis == (Vec3{0.F, 0.F, 1.F}) &&
               round.lights.back().angle == 0.01F);
        assert(round.cameras.back().dof &&
               round.cameras.back().fstop == 1.4F &&
               round.cameras.back().focus_distance == 3.25F &&
               round.cameras.back().aperture_blades == 7 &&
               round.cameras.back().aperture_rotation == 0.5F &&
               round.cameras.back().aperture_ratio == 1.75F &&
               round.cameras.back().focus_object == 0);
        assert(round.draws.front().bsdf.emission_sampling ==
                   EmissionSampling::back &&
               round.materials.front().bsdf.emission_sampling ==
                   EmissionSampling::back);
        assert(round.textures.back().sampler ==
               p.preview_scene->textures.back().sampler);
        assert(round.draws.front().face_sets ==
                   p.preview_scene->draws.front().face_sets &&
               round.draws.front().hidden ==
                   p.preview_scene->draws.front().hidden &&
               round.draws.front().hand ==
                   p.preview_scene->draws.front().hand);
        assert(round.draws.front().bsdf ==
               p.preview_scene->draws.front().bsdf);
        assert(round.draws.front().volume ==
                   p.preview_scene->draws.front().volume &&
               !round.draws.front().volume.surface);
        assert(round.materials == p.preview_scene->materials &&
               round.draws.front().material == 0 &&
               round.materials.front().name == "Glaze");
    }
    // V8 frames the legacy payload with a codec and expanded-size declaration.
    // This fixture is deliberately repetitive, so compression must be selected
    // and the bytes on disk must be smaller than the expanded payload.
    {
        std::ifstream file(path, std::ios::binary);
        std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file),
                                        {}};
        file.close();
        const auto little = [&](std::size_t at, int count) {
            std::uint64_t value{};
            for (int i = 0; i < count; ++i)
                value |= static_cast<std::uint64_t>(
                             bytes[at + static_cast<std::size_t>(i)])
                         << (i * 8);
            return value;
        };
        assert(little(8, 4) == project_format_version && little(28, 4) == 1U);
        assert(little(12, 8) < little(32, 8));

        // A valid outer checksum cannot authorize an expansion above the
        // package limit. This exercises the bound before the decoder allocates
        // output.
        auto bomb = bytes;
        const std::uint64_t oversized = 512ULL * 1024ULL * 1024ULL + 1ULL;
        for (int i = 0; i < 8; ++i)
            bomb[32U + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>(oversized >> (i * 8));
        std::uint64_t checksum = 1469598103934665603ULL;
        for (std::size_t i = 28; i < bomb.size(); ++i) {
            checksum ^= bomb[i];
            checksum *= 1099511628211ULL;
        }
        for (int i = 0; i < 8; ++i)
            bomb[20U + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>(checksum >> (i * 8));
        const auto bomb_path = std::filesystem::temp_directory_path() /
                               "formwright_project_bomb.andcc";
        {
            std::ofstream out(bomb_path, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char *>(bomb.data()),
                      static_cast<std::streamsize>(bomb.size()));
        }
        bool rejected = false;
        try {
            (void)load_project(bomb_path);
        } catch (const std::exception &) {
            rejected = true;
        }
        assert(rejected);
        std::filesystem::remove(bomb_path);

        // A truncated frame with a recomputed checksum reaches structural
        // length validation instead of being dismissed only as checksum
        // corruption.
        auto truncated = bytes;
        truncated.pop_back();
        const auto stored_size =
            static_cast<std::uint64_t>(truncated.size() - 28U);
        for (int i = 0; i < 8; ++i)
            truncated[12U + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>(stored_size >> (i * 8));
        checksum = 1469598103934665603ULL;
        for (std::size_t i = 28; i < truncated.size(); ++i) {
            checksum ^= truncated[i];
            checksum *= 1099511628211ULL;
        }
        for (int i = 0; i < 8; ++i)
            truncated[20U + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>(checksum >> (i * 8));
        const auto truncated_path = std::filesystem::temp_directory_path() /
                                    "formwright_project_truncated.andcc";
        {
            std::ofstream out(truncated_path,
                              std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char *>(truncated.data()),
                      static_cast<std::streamsize>(truncated.size()));
        }
        rejected = false;
        try {
            (void)load_project(truncated_path);
        } catch (const std::exception &) {
            rejected = true;
        }
        assert(rejected);
        std::filesystem::remove(truncated_path);
    }
    // A crash before rename leaves only `.tmp`; opening continues to use the
    // last durable main file, and the next save replaces the stale temp.
    {
        std::ofstream stale(path.string() + ".tmp",
                            std::ios::binary | std::ios::trunc);
        stale << "partial";
    }
    loaded = load_project(path);
    assert(!loaded.recovered_from_backup &&
           loaded.project.scene.meshes().size() == 1);
    assert(std::filesystem::exists(path.string() + ".tmp"));
    save_project_atomic(path, p);
    // Installation is completed by a durable rename; a crash leftover must not
    // be mistaken for a project or survive a successful save.
    assert(!std::filesystem::exists(path.string() + ".tmp"));
    assert(loaded.project.seams == p.seams &&
           loaded.project.seam_source == p.seam_source);
    assert(loaded.project.preview_scene.has_value());
    assert(loaded.project.preview_scene->objects.size() == 3);
    assert(loaded.project.preview_scene->objects.front().name ==
           "Renamed Cube");
    assert(loaded.project.preview_scene->objects.front().persistent_id == 77);
    assert(loaded.project.preview_scene->objects[0].sibling_order == 2);
    assert(loaded.project.preview_scene->objects[1].sibling_order == 0);
    assert(loaded.project.preview_scene->objects[2].sibling_order == 1);
    {
        const auto tree = preview_outliner(*loaded.project.preview_scene);
        assert(tree.roots.size() == 3 && tree.roots[0] == 1 &&
               tree.roots[1] == 2 && tree.roots[2] == 0);
    }
    assert(loaded.project.preview_scene->vertices ==
           p.preview_scene->vertices);
    assert(loaded.project.preview_scene->indices == p.preview_scene->indices);
    assert(loaded.project.preview_scene->lights.size() == 3);
    assert(loaded.project.preview_scene->lights[1].intensity == 42.F);
    assert(loaded.project.preview_scene->cameras.size() == 1);
    assert(loaded.project.preview_scene->cameras.front().vertical_fov == 0.9F);
    assert((loaded.project.preview_scene->cameras.front().position ==
            Vec3{6.F, 7.F, 8.F}));
    assert((loaded.project.preview_scene->cameras.front().direction ==
            Vec3{0.F, 0.F, -1.F}));
    const auto reopened_scene = load_scene_file(path);
    assert(reopened_scene.objects.front().name == "Renamed Cube");
    assert(reopened_scene.vertices == p.preview_scene->vertices);
    {
        // Opening a project seeds the bridge from its transactional scene, so
        // a renamed object's stable identity and transform are not replaced by
        // a fresh preview-only object during viewport setup.
        Scene durable;
        const ObjectId id{77};
        Transform moved;
        moved.translation = {3.F, 4.F, 5.F};
        assert(!durable.apply({{CreateObject{
            {id, "Renamed Cube", std::nullopt, std::nullopt, moved}}}}));
        SceneBridge bridge;
        bridge.attach(*loaded.project.preview_scene, {}, &durable);
        assert(bridge.id_at(0) == id);
        const auto restored = bridge.history().scene().objects().find(id);
        assert(restored != bridge.history().scene().objects().end());
        assert(restored->second.name == "Renamed Cube");
        assert(restored->second.transform == moved);
        auto with_deleted = *loaded.project.preview_scene;
        with_deleted.objects.push_back(
            {"Deleted", 0, 0, -1, PreviewNodeKind::object,
             PreviewObjectType::empty, false, false, 88});
        SceneBridge deleted_bridge;
        deleted_bridge.attach(with_deleted, {}, &durable);
        assert(deleted_bridge.id_at(with_deleted.objects.size() - 1) ==
               ObjectId{88});
        assert(!deleted_bridge.history().scene().objects().contains(
            ObjectId{88}));
    }
    assert(loaded.source_version == project_format_version &&
           loaded.project.painted.size() == 1);
    // Format 18: whether the preview textures already show the stacks survives
    // a save, and defaults to unbound, so opening binds as before.
    assert(!loaded.project.painted_bound);
    {
        auto bound = p;
        bound.painted_bound = true;
        save_project_atomic(path, bound);
        assert(load_project(path).project.painted_bound);
        save_project_atomic(path, p);
    }
    {
        const auto &set = loaded.project.painted.front();
        assert(set.object == "Cube" && set.resolution == 4 &&
               set.layers.size() == 1);
        const auto &restored = set.layers.front();
        assert(restored.name == "Base" && !restored.visible &&
               restored.blend == LayerBlend::multiply &&
               restored.opacity == 0.75F);
        for (std::size_t c = 0; c < painted_channel_count; ++c) {
            assert(restored.channels[c].width == 4 &&
                   restored.channels[c].rgba.size() == 64U);
            assert(restored.channels[c].rgba.front() ==
                   static_cast<std::uint8_t>(c * 7 + 1));
        }
        assert(restored.channels[8].authored &&
               !restored.channels[7].authored && !restored.channel_on[7] &&
               restored.channel_on[8] && restored.influence[9] == 0.25F);
        assert(!loaded.project.extensions.contains("paint.subchannels"));
    }
    save_project_atomic(path, p);
    assert(std::filesystem::exists(backup));
    {
        std::ofstream corrupt(path, std::ios::binary | std::ios::trunc);
        corrupt << "broken";
    }
    loaded = load_project(path);
    assert(loaded.recovered_from_backup);
    std::filesystem::remove(path, ec);
    std::filesystem::remove(backup, ec);
    // A failed replacement must not leave a stale temp file that could be
    // mistaken for a later save. Pointing at a directory makes installation
    // fail portably after the temp file has been written.
    auto blocked =
        std::filesystem::temp_directory_path() / "formwright_project_blocked";
    std::filesystem::remove_all(blocked, ec);
    std::filesystem::create_directory(blocked);
    bool save_failed = false;
    try {
        save_project_atomic(blocked, p);
    } catch (const std::exception &) {
        save_failed = true;
    }
    assert(save_failed && !std::filesystem::exists(blocked.string() + ".tmp"));
    std::filesystem::remove_all(blocked, ec);
    // --- painted texture export
    // ------------------------------------------------ The stack a session
    // hands over: an opaque base seeded from the material, plus one painted
    // layer that touches two of the six channels. Export has to write those
    // two, leave the four still-flat ones alone, and hand back bytes that
    // decode to exactly what the compositor produced.
    {
        constexpr std::size_t n = 8;
        const auto dim = static_cast<std::uint32_t>(n);
        const auto fill = [&](PaintedLayer &target, std::uint8_t r,
                              std::uint8_t g, std::uint8_t b, std::uint8_t a) {
            for (auto &ch : target.channels) {
                ch.width = dim;
                ch.height = dim;
                ch.rgba.assign(n * n * 4U, 0);
                for (std::size_t i = 0; i < n * n; ++i) {
                    ch.rgba[i * 4] = r;
                    ch.rgba[i * 4 + 1] = g;
                    ch.rgba[i * 4 + 2] = b;
                    ch.rgba[i * 4 + 3] = a;
                }
            }
        };
        PaintedTextureSet set;
        set.object = "Test Cube";
        set.resolution = dim;
        PaintedLayer seeded;
        seeded.name = "Base";
        fill(seeded, 60, 60, 60, 255);
        // Every channel starts at its own flat constant, so a channel that
        // stays flat can only be one nobody painted.
        for (std::size_t c = 0; c < painted_channel_count; ++c)
            for (std::size_t i = 0; i < n * n; ++i)
                seeded.channels[c].rgba[i * 4] =
                    static_cast<std::uint8_t>(20 + c * 10);
        PaintedLayer top;
        top.name = "Layer 2";
        fill(top, 0, 0, 0, 0);
        // Premultiplied opaque texels, which is what the dab pass writes: red
        // on base colour, mid grey on roughness, nothing anywhere else.
        constexpr std::size_t spot = 3U * n + 5U;
        const auto ci = [](PbrChannel c) {
            return static_cast<std::size_t>(c);
        };
        top.channels[ci(PbrChannel::base_color)].rgba[spot * 4] = 255;
        top.channels[ci(PbrChannel::base_color)].rgba[spot * 4 + 3] = 255;
        top.channels[ci(PbrChannel::roughness)].rgba[spot * 4] = 153;
        top.channels[ci(PbrChannel::roughness)].rgba[spot * 4 + 1] = 153;
        top.channels[ci(PbrChannel::roughness)].rgba[spot * 4 + 2] = 153;
        top.channels[ci(PbrChannel::roughness)].rgba[spot * 4 + 3] = 255;
        set.layers.push_back(seeded);
        set.layers.push_back(top);
        // An opaque "over" replaces the base exactly where it lands and leaves
        // it untouched everywhere else, so the flatten is checkable byte for
        // byte.
        const auto flat_base =
            composite_painted_channel(set, ci(PbrChannel::base_color));
        assert(flat_base.width == dim && flat_base.height == dim &&
               flat_base.rgba.size() == n * n * 4U);
        assert(flat_base.rgba[spot * 4] == 255 &&
               flat_base.rgba[spot * 4 + 1] == 0 &&
               flat_base.rgba[spot * 4 + 3] == 255);
        assert(flat_base.rgba[0] == 20 && flat_base.rgba[3] == 255);
        assert(!painted_channel_is_flat(flat_base));
        assert(painted_channel_is_flat(
            composite_painted_channel(set, ci(PbrChannel::metallic))));
        // A hidden layer contributes nothing, exactly as it does not in the
        // viewport.
        {
            auto hidden = set;
            hidden.layers[1].visible = false;
            assert(painted_channel_is_flat(composite_painted_channel(
                hidden, ci(PbrChannel::base_color))));
        }
        auto dir =
            std::filesystem::temp_directory_path() / "formwright_export_test";
        std::error_code dir_ec;
        std::filesystem::remove_all(dir, dir_ec);
        const auto written = export_painted_textures(dir, "scene", set);
        // Two channels carry paint, so two files exist and the other four do
        // not.
        assert(written.size() == 2);
        assert(written[0].channel == "base_color" &&
               written[1].channel == "roughness");
        assert(written[0].path.filename() == "scene_Test_Cube_base_color.png");
        assert(written[1].path.filename() == "scene_Test_Cube_roughness.png");
        for (std::size_t c = 0; c < painted_channel_count; ++c) {
            const auto name = std::string("scene_Test_Cube_") +
                              painted_channel_names[c] + ".png";
            const bool expected = c == ci(PbrChannel::base_color) ||
                                  c == ci(PbrChannel::roughness);
            assert(std::filesystem::exists(dir / name) == expected);
        }
        // Round trip: the file on disk decodes back to the composited texels
        // bit for bit. Nothing applies a transfer function on the way out,
        // which is what keeps sRGB base colour and linear roughness both
        // correct.
        std::ifstream file(written.front().path, std::ios::binary);
        assert(file);
        const std::vector<std::uint8_t> bytes{
            std::istreambuf_iterator<char>(file),
            std::istreambuf_iterator<char>()};
        assert(bytes == written.front().png);
        std::uint32_t rw{}, rh{};
        const auto decoded = decode_png_rgba8(bytes, rw, rh);
        file.close();
        // Row 0 of a paint target is the bottom of the atlas and row 0 of a
        // PNG is its top, so the file is the vertical mirror of the composite.
        // Pinning it here is what keeps an exported map the right way up in
        // Blender.
        std::vector<std::uint8_t> mirrored(flat_base.rgba.size());
        for (std::size_t y = 0; y < n; ++y)
            std::copy_n(flat_base.rgba.begin() +
                            static_cast<std::ptrdiff_t>((n - 1U - y) * n * 4U),
                        n * 4U,
                        mirrored.begin() +
                            static_cast<std::ptrdiff_t>(y * n * 4U));
        assert(rw == dim && rh == dim && decoded == mirrored);
        assert(
            decoded[(static_cast<std::size_t>(n - 1U - 3U) * n + 5U) * 4U] ==
            255); // the painted texel, flipped
        // A deliberately solid authored channel must still be exported.
        PaintedTextureSet solid;
        solid.object = "Solid";
        solid.resolution = 2;
        PaintedLayer solid_layer;
        solid_layer.channels[ci(PbrChannel::metallic)].width = 2;
        solid_layer.channels[ci(PbrChannel::metallic)].height = 2;
        solid_layer.channels[ci(PbrChannel::metallic)].rgba.assign(16, 77);
        solid_layer.channels[ci(PbrChannel::metallic)].authored = true;
        solid.layers.push_back(solid_layer);
        const auto solid_written =
            export_painted_textures(dir, "solid", solid);
        assert(solid_written.size() == 1 &&
               solid_written.front().channel == "metallic");
        std::filesystem::remove_all(dir, dir_ec);
    }
    // Dijkstra seam paths weld UV-corner duplicates and prefer the geometric
    // route, so a diagonal shortcut wins over a longer perimeter walk.
    const std::vector<SeamVertex> path_verts{{{0.F, 0.F, 0.F}, 0.F, 0.F},
                                             {{1.F, 0.F, 0.F}, 1.F, 0.F},
                                             {{1.F, 1.F, 0.F}, 1.F, 1.F},
                                             {{0.F, 1.F, 0.F}, 0.F, 1.F},
                                             {{0.5F, 0.5F, 0.F}, 0.5F, 0.5F}};
    const std::vector<std::uint32_t> path_indices{0, 1, 4, 1, 2, 4,
                                                  2, 3, 4, 3, 0, 4};
    const auto seam_path = uv_shortest_path(path_verts, path_indices, 0, 2);
    assert(seam_path.size() == 2);
    assert((seam_path.front().p0 == Vec3{0.F, 0.F, 0.F} ||
            seam_path.front().p1 == Vec3{0.F, 0.F, 0.F}));
    // The graph is what an interactive tool holds onto: building it is linear
    // in the mesh and a seam tool asks for a path on every mouse motion, so
    // the two halves have to be separable. A reused graph must answer exactly
    // as the one-shot call does, however many times it is asked.
    {
        const UvPathGraph graph(path_verts, path_indices);
        assert(!graph.empty());
        assert(graph.corner_count() == path_verts.size());
        assert(graph.shortest_path(0, 2) == seam_path);
        assert(graph.shortest_path(0, 2) == seam_path);
        // Welded duplicates resolve to one node, so a path between two corners
        // of the same position is empty rather than a zero-length edge.
        assert(graph.shortest_path(1, 1).empty());
        assert(graph.welded_position(2) == (Vec3{1.F, 1.F, 0.F}));
        // Out-of-range corners are a question with no answer, not a crash.
        assert(graph.shortest_path(0, 99).empty());
        // A UV-corner duplicate of vertex 0 must share its node: the path from
        // the duplicate is the path from the original.
        std::vector<SeamVertex> split = path_verts;
        split.push_back({{0.F, 0.F, 0.F}, 0.25F, 0.75F});
        const UvPathGraph welded(split, path_indices);
        assert(
            welded.shortest_path(static_cast<std::uint32_t>(split.size() - 1),
                                 2) == seam_path);
        // A mesh with no triangles has no graph, and asking it anything is
        // empty.
        const UvPathGraph none(path_verts, {});
        assert(none.empty() && none.shortest_path(0, 2).empty());
    }
    {
        std::vector<SeamVertex> projected{{{-2.F, 0.F, 0.F}, 9.F, 9.F},
                                          {{2.F, 0.F, 0.F}, 9.F, 9.F},
                                          {{2.F, 4.F, 0.F}, 9.F, 9.F},
                                          {{-2.F, 4.F, 0.F}, 9.F, 9.F}};
        const std::vector<std::uint32_t> triangles{0, 1, 2, 0, 2, 3};
        assert(unwrap_planar_uvs(projected, triangles) == 2);
        for (const auto &v : projected)
            assert(v.u >= 0.F && v.u <= 1.F && v.v >= 0.F && v.v <= 1.F);
        assert(projected[0].u == 0.F && projected[0].v == 0.F);
        assert(projected[2].u == 1.F && projected[2].v == 1.F);
        const std::vector<std::uint32_t> invalid{0, 7, 1};
        assert(unwrap_planar_uvs(projected, invalid) == 0);
    }
    // v21: layer masks, fill layers and the separable blend modes survive a
    // save, and the flattener honours both.
    {
        Project masked;
        PaintedTextureSet set{"Box", 2, {}, {}};
        PaintedLayer under;
        under.name = "Base";
        for (auto &ch : under.channels)
            ch = {2, 1, {128, 128, 128, 255, 128, 128, 128, 255}, true};
        PaintedLayer top;
        top.name = "Rust";
        top.blend = LayerBlend::overlay;
        top.fill = R"({"format": "formwright.material/1", "nodes": []})";
        top.fill_scale = 4.F;
        top.fill_projection = FillProjection::triplanar;
        top.fill_sharpness = 6.F;
        for (auto &ch : top.channels)
            ch = {2, 1, {255, 255, 255, 255, 255, 255, 255, 255}, true};
        top.mask = {2, 1, {255, 255, 255, 255, 0, 0, 0, 255}, true};
        top.mask_stack = R"({"start": 1, "effects": [{"kind": "paint"}]})";
        top.mask_paint = {2, 1, {0, 0, 0, 0, 0, 0, 0, 255}, true};
        set.layers = {under, top};
        masked.painted.push_back(set);
        const auto mask_path = std::filesystem::temp_directory_path() /
                               "formwright_layer_masks.andcc";
        save_project_atomic(mask_path, masked);
        const auto reopened = load_project(mask_path);
        const auto &back = reopened.project.painted.at(0).layers.at(1);
        assert(back.blend == LayerBlend::overlay && back.fill == top.fill &&
               back.fill_scale == 4.F &&
               back.fill_projection == FillProjection::triplanar &&
               back.fill_sharpness == 6.F && back.mask_enabled &&
               back.mask.width == 2 && back.mask.rgba == top.mask.rgba &&
               back.mask_stack == top.mask_stack &&
               back.mask_paint.rgba == top.mask_paint.rgba);
        assert(reopened.project.painted[0].layers[0].mask.width == 0);
        const auto flat =
            composite_painted_channel(reopened.project.painted[0], 0);
        // Overlay of white on mid gray brightens it; the masked-out texel
        // keeps the under untouched.
        assert(flat.rgba[0] > 200 && flat.rgba[4] == 128);
        auto disabled = reopened.project.painted[0];
        disabled.layers[1].mask_enabled = false;
        assert(composite_painted_channel(disabled, 0).rgba[4] > 200);
        std::filesystem::remove(mask_path);
        // The four original modes keep their fixed-function forms, and every
        // separable mode leaves a lone layer as itself.
        const PremultipliedRgba half{0.25F, 0.25F, 0.25F, 0.5F};
        const auto over = blend_premultiplied({}, half, LayerBlend::normal);
        assert(over.r == 0.25F && over.a == 0.5F);
        for (auto mode = static_cast<int>(LayerBlend::overlay);
             mode < static_cast<int>(LayerBlend::count); ++mode) {
            const auto alone =
                blend_premultiplied({}, half, static_cast<LayerBlend>(mode));
            assert(std::abs(alone.r - 0.25F) < 1e-6F && alone.a == 0.5F);
            assert(std::string(layer_blend_name(
                       static_cast<LayerBlend>(mode))) != "?");
        }
        const auto dark =
            blend_premultiplied({0.8F, 0.8F, 0.8F, 1.F},
                                {0.2F, 0.2F, 0.2F, 1.F}, LayerBlend::darken);
        assert(std::abs(dark.r - 0.2F) < 1e-6F);
    }
    // v23: painted normal/height texels retain values between 8-bit steps.
    {
        Project deep;
        PaintedTextureSet set{"Deep", 2, {}, {}};
        PaintedLayer deep_layer;
        deep_layer.name = "Paint";
        for (auto &ch : deep_layer.channels)
            ch = {2, 2, std::vector<std::uint8_t>(16, 255), true};
        for (const auto channel : {3U, 4U}) {
            auto &ch = deep_layer.channels[channel];
            ch.rgba16.assign(16, 65535);
            for (std::size_t i = 0; i < 16; i += 4)
                ch.rgba16[i] = 12345;
        }
        set.layers.push_back(deep_layer);
        deep.painted.push_back(set);
        const auto deep_path = std::filesystem::temp_directory_path() /
                               "formwright_deep_paint.andcc";
        save_project_atomic(deep_path, deep);
        const auto loaded_deep = load_project(deep_path);
        for (const auto channel : {3U, 4U}) {
            const auto &back =
                loaded_deep.project.painted[0].layers[0].channels[channel];
            assert(back.rgba16 == deep_layer.channels[channel].rgba16);
            assert(composite_painted_channel(loaded_deep.project.painted[0],
                                             channel)
                       .rgba16[0] == 12345);
        }
        std::filesystem::remove(deep_path);
    }
    // A filter layer changes the flattened stack below it, in the channels it
    // is set on, as far as its opacity reaches -- and survives a save.
    {
        Project filtered;
        PaintedTextureSet set{"Filtered", 2, {}, {}};
        PaintedLayer under;
        under.name = "Base";
        for (auto &ch : under.channels)
            ch = {2, 2, std::vector<std::uint8_t>(16, 255), true};
        for (std::size_t i = 0; i < 16; i += 4)
            under.channels[0].rgba[i] = 51; // red 0.2, green and blue 1
        PaintedLayer filter;
        filter.name = "Invert";
        filter.opacity = 0.5F;
        filter.filter =
            layer_filter_to_json({.kind = LayerFilterKind::invert});
        for (auto &ch : filter.channels)
            ch = {1, 1, std::vector<std::uint8_t>(4, 0), false};
        filter.channels[0].authored = true; // base colour only
        set.layers = {under, filter};
        filtered.painted.push_back(set);
        const auto filter_path =
            dcc::test::scratch_path("formwright_filter", ".andcc");
        save_project_atomic(filter_path, filtered);
        const auto reloaded = load_project(filter_path).project;
        std::filesystem::remove(path);
        assert(reloaded.painted[0].layers[1].filter == filter.filter);
        // Ids no one set are numbered in stack order; set ones are kept.
        assert(reloaded.painted[0].layers[0].id == 0 &&
               reloaded.painted[0].layers[1].id == 1);
        {
            auto numbered = filtered;
            numbered.painted[0].layers[0].id = 9;
            numbered.painted[0].layers[1].id = 5;
            const auto ids_path =
                dcc::test::scratch_path("formwright_layer_ids", ".andcc");
            save_project_atomic(ids_path, numbered);
            const auto ids = load_project(ids_path).project;
            std::filesystem::remove(ids_path);
            assert(ids.painted[0].layers[0].id == 9 &&
                   ids.painted[0].layers[1].id == 5);
        }
        const auto base_colour =
            composite_painted_channel(reloaded.painted[0], 0);
        // Half way from 0.2 to its inverse 0.8, and from 1 to 0.
        assert(std::abs(base_colour.rgba[0] - 128) <= 1);
        assert(std::abs(base_colour.rgba[1] - 128) <= 1);
        assert(base_colour.rgba[3] == 255);
        // Roughness is not one of its channels: untouched.
        assert(composite_painted_channel(reloaded.painted[0], 1).rgba[0] ==
               255);
        // A blur composites the whole stack below it, and lands where the
        // core blur says: a black-white step across the base colour.
        {
            auto soft = filtered;
            auto &under_layer = soft.painted[0].layers[0];
            for (auto &ch : under_layer.channels)
                ch = {8, 8, std::vector<std::uint8_t>(256, 255), true};
            for (std::size_t i = 0; i < 64; ++i)
                if (i % 8 < 4)
                    for (std::size_t k = 0; k < 3; ++k)
                        under_layer.channels[0].rgba[i * 4 + k] = 0;
            const LayerFilter blur{.kind = LayerFilterKind::blur,
                                   .radius = 0.25F};
            auto &blur_layer = soft.painted[0].layers[1];
            blur_layer.filter = layer_filter_to_json(blur);
            blur_layer.opacity = 1.F;
            const auto flat = composite_painted_channel(soft.painted[0], 0);
            std::vector<PremultipliedRgba> step(64);
            for (std::size_t i = 0; i < 64; ++i) {
                const float v = i % 8 < 4 ? 0.F : 1.F;
                step[i] = {v, v, v, 1.F};
            }
            const auto around = blur_premultiplied(step, 8, 8, 2);
            for (std::size_t i = 0; i < 64; ++i) {
                const auto want =
                    apply_spatial_filter(step[i], around[i], blur);
                assert(std::abs(flat.rgba[i * 4] -
                                std::lround(want.r * 255.F)) <= 1);
            }
            assert(flat.rgba[3 * 4] > 0 && flat.rgba[3 * 4] < 128);
            // Roughness is not one of its channels: a flat 1 stays one.
            assert(composite_painted_channel(soft.painted[0], 1).rgba[12] ==
                   255);
        }
        // A filter load cannot read is refused, not ignored.
        auto broken = filtered;
        broken.painted[0].layers[1].filter = R"({"kind":"emboss"})";
        const auto broken_path =
            dcc::test::scratch_path("formwright_filter_bad", ".andcc");
        save_project_atomic(broken_path, broken);
        bool threw = false;
        try {
            static_cast<void>(load_project(broken_path));
        } catch (const std::exception &) {
            threw = true;
        }
        std::filesystem::remove(broken_path);
        std::filesystem::remove(broken_path.string() + ".bak");
        assert(threw);
    }
    // The weld groups coincident points; it must still give exactly the
    // point-by-point answer, including chains that reach a lower index
    // through a neighbour and pairs straddling a cell wall.
    {
        const float eps = 0.01F;
        std::vector<dcc::Vec3> points;
        std::uint32_t state = 12345;
        const auto next = [&] {
            state = state * 1664525U + 1013904223U;
            return static_cast<float>(state >> 8) / 16777216.F;
        };
        for (int i = 0; i < 3000; ++i) {
            const auto roll = next();
            if (roll < 0.3F && !points.empty()) // an exact duplicate
                points.push_back(points[static_cast<std::size_t>(
                    next() * static_cast<float>(points.size()))]);
            else if (roll < 0.6F && !points.empty()) { // just inside eps
                auto near = points[static_cast<std::size_t>(
                    next() * static_cast<float>(points.size()))];
                near.x += eps * 0.9F * (next() - 0.5F);
                points.push_back(near);
            } else
                points.push_back({next() * 0.2F, next() * 0.2F, 0.F});
        }
        const auto got = dcc::detail::weld_points(points, eps);
        std::vector<std::uint32_t> want(points.size());
        for (std::size_t i = 0; i < points.size(); ++i) {
            auto rep = static_cast<std::uint32_t>(i);
            for (std::size_t j = 0; j < i; ++j) {
                const float dx = points[j].x - points[i].x,
                            dy = points[j].y - points[i].y,
                            dz = points[j].z - points[i].z;
                if (dx * dx + dy * dy + dz * dz <= eps * eps)
                    rep = std::min(rep, want[j]);
            }
            want[i] = rep;
        }
        assert(got == want);
    }
    // A partly unwrapped sculpt: 40k triangles collapsed onto one UV point
    // and one real triangle. The fast path for "nothing unwrapped" does not
    // apply, and the weld used to go quadratic in that one cell (minutes).
    {
        std::vector<SeamVertex> verts;
        std::vector<std::uint32_t> indices;
        for (std::uint32_t t = 0; t < 40000; ++t) {
            const auto x = static_cast<float>(t % 200),
                       y = static_cast<float>(t / 200);
            for (const auto &[dx, dy] :
                 {std::pair{0.F, 0.F}, {1.F, 0.F}, {0.F, 1.F}}) {
                indices.push_back(static_cast<std::uint32_t>(verts.size()));
                verts.push_back({{x + dx, y + dy, 0.F}, 0.F, 0.F});
            }
        }
        for (const auto &[u, v] :
             {std::pair{0.2F, 0.2F}, {0.8F, 0.2F}, {0.2F, 0.8F}}) {
            indices.push_back(static_cast<std::uint32_t>(verts.size()));
            verts.push_back({{500.F + u, v, 0.F}, u, v});
        }
        const auto partial = build_uv_island_layout(verts, indices);
        assert(partial.textured_triangles == 1 && partial.islands == 1);
    }
    // Folders (format 27): pass-through, scaling and hiding what they hold;
    // saved with their members, and refused when a member is not below one.
    {
        Project foldered;
        PaintedTextureSet set{"Cube", 1, {}, {}};
        PaintedLayer black;
        black.name = "Base";
        black.id = 1;
        for (auto &ch : black.channels)
            ch = {1, 1, {0, 0, 0, 255}, true};
        PaintedLayer white = black;
        white.name = "White";
        white.id = 2;
        white.parent = 3;
        for (auto &ch : white.channels)
            ch = {1, 1, {255, 255, 255, 255}, true};
        PaintedLayer folder;
        folder.name = "Folder";
        folder.id = 3;
        folder.folder = true;
        folder.opacity = 0.5F;
        for (auto &ch : folder.channels)
            ch = {1, 1, {0, 0, 0, 0}, true};
        set.layers = {black, white, folder};
        foldered.painted.push_back(set);
        const std::span<const PaintedLayer> layers(set.layers);
        assert(folder_opacity(layers, 1) == 0.5F &&
               folder_opacity(layers, 0) == 1.F);
        assert(folder_block_start(layers, 2) == 1 &&
               folder_block_start(layers, 0) == 0);
        // Half of white over black; the folder's own texels never show.
        assert(std::abs(composite_painted_channel(set, 0).rgba[0] - 128) <= 1);
        const auto folder_path =
            dcc::test::scratch_path("formwright_folders", ".andcc");
        save_project_atomic(folder_path, foldered);
        const auto back = load_project(folder_path).project.painted[0];
        assert(back.layers[2].folder && back.layers[1].parent == 3 &&
               back.layers[0].parent == 0 && !back.layers[1].folder);
        // A hidden folder hides its members.
        auto hidden = foldered;
        hidden.painted[0].layers[2].visible = false;
        assert(composite_painted_channel(hidden.painted[0], 0).rgba[0] == 0);
        // A member above its folder is refused on load.
        auto inverted = foldered;
        std::swap(inverted.painted[0].layers[1],
                  inverted.painted[0].layers[2]);
        // A path of its own: a load falls back to the last good save.
        std::filesystem::remove(folder_path);
        const auto inverted_path =
            dcc::test::scratch_path("formwright_folders_bad", ".andcc");
        save_project_atomic(inverted_path, inverted);
        bool refused = false;
        try {
            static_cast<void>(load_project(inverted_path));
        } catch (const std::runtime_error &) {
            refused = true;
        }
        std::filesystem::remove(inverted_path);
        assert(refused);
    }
    std::cout << "texture, baking, and project tests passed\n";
}
