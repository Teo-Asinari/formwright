#pragma once
#include "dcc/core.hpp"
#include "dcc/fill_projection.hpp"
#include "dcc/preview_io.hpp"
#include "dcc/texture_paint.hpp"
#include "dcc/voxel_sculpt.hpp"
#include <array>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
namespace dcc {
// Returns a stable, dependency-free content address for opaque package data.
// The prefix leaves room for stronger algorithms in future format versions.
[[nodiscard]] std::string
content_address(std::span<const std::uint8_t> bytes) noexcept;
// GPU paint sessions own seven RGBA8 channel targets per layer. Persisting
// those targets as 8-bit keeps a 2K seven-channel stack in tens of megabytes,
// where the linear-float PbrMaterialDocument would need hundreds, and it
// restores exactly what the session had on the GPU.
// The first seven are the core channels every format since 5 stores in
// the layer record; the rest are Blender's emission and subsurface
// subchannels -- emission strength, subsurface radius, subsurface scale --
// kept in the "paint.subchannels" extension block, absent from older files.
inline constexpr std::size_t painted_channel_count = 10;
inline constexpr std::size_t painted_core_channel_count = 7;
struct PaintedChannel {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> rgba;
    // Pixel uniformity does not tell us whether a user authored a solid map.
    bool authored{};
    // The same texels at 16 bits a component, for the channels painted that
    // deep (normal and height, project format 23); empty otherwise. `rgba`
    // is always present, rounded, for everything that reads 8 bits.
    std::vector<std::uint16_t> rgba16{};
};
struct PaintedLayer {
    std::string name;
    bool visible{true};
    float opacity{1.F};
    LayerBlend blend{LayerBlend::normal};
    std::array<PaintedChannel, painted_channel_count> channels;
    // A gray layer mask (red is read), or 0x0 for none. It scales the
    // layer's coverage in every channel (project format 21).
    PaintedChannel mask;
    bool mask_enabled{true};
    // A fill layer: the material graph JSON its channels were rendered from,
    // and how many times it repeats across the UVs. Channels still hold the
    // rendered texels, so a project opens without re-rendering.
    std::string fill;
    float fill_scale{1.F};
    // How the fill is laid on the mesh, and the tri-planar blend's sharpness
    // (project format 26; older fills are UV-mapped).
    FillProjection fill_projection{FillProjection::uv};
    float fill_sharpness{kDefaultTriplanarSharpness};
    // The mask as a stack (project format 22): its mask_stack_to_json, and
    // the texture its paint effects read -- premultiplied, alpha the painted
    // coverage. `mask` above stays the flattened result every reader without
    // a GPU uses. An empty stack with a mask is a format 21 mask: one paint
    // effect that covers everything.
    std::string mask_stack;
    PaintedChannel mask_paint;
    // Unique within its stack and stable across saves (project format 25):
    // what an anchor mask effect names the layer by. Older projects number
    // their layers in stack order.
    std::uint32_t id{};
    // A filter layer (project format 24): its layer_filter_to_json, empty for
    // any other layer. It changes the stack below in the channels whose
    // `authored` flag is set; its own texels are unused.
    std::string filter;
    // Folders (project format 27, see dcc/layer_folders.hpp): a folder has
    // no texels of its own; `parent` is the id of the folder holding this
    // layer, 0 at the top level.
    bool folder{};
    std::uint32_t parent{};
    // Per channel: whether the layer contributes it at all, and how much
    // (0..1, times the layer's opacity), as Impasto's per-channel influence.
    // Project format 41; older layers use every channel fully.
    std::array<bool, painted_channel_count> channel_on{
        true, true, true, true, true, true, true, true, true, true};
    std::array<float, painted_channel_count> influence{
        1.F, 1.F, 1.F, 1.F, 1.F, 1.F, 1.F, 1.F, 1.F, 1.F};
    [[nodiscard]] float channel_weight(std::size_t c) const {
        return c < painted_channel_count && channel_on[c] ? influence[c] : 0.F;
    }
};
// `object` is the object painted; `shared` names other objects that show
// the same stack, as objects sharing a material do (project format 13). A
// 1x1 channel is a constant: every texel of the stack's size has that value.
struct PaintedTextureSet {
    std::string object{};
    std::uint32_t resolution{};
    std::vector<PaintedLayer> layers{};
    std::vector<std::string> shared{};
    // The high-poly object the stack's "Baked details" layer was baked from,
    // by name; empty for none (the object baked from itself). Format 39.
    std::string bake_source{};
    // What Paint seeded the Base layer from -- the object's own maps before
    // any paint was published onto them -- one per core channel (a 1x1 for
    // a constant), or empty. Kept for Game-Ready Copies, whose refresh
    // tells strokes on Base from the bake by it (paint_reproject.hpp). The
    // "paint.seed" extension block.
    std::vector<PaintedChannel> seed{};
};
// What lights the scene besides its own lights (the viewport's World
// settings). `source`: 0 auto, 1 procedural sky, 2 HDRI, 3 the scene's
// world colour, 4 none. The HDRI is referenced by path, not embedded.
struct ProjectWorld {
    std::uint32_t source{};
    std::string hdri;
    float strength{1.F};
    float rotation{}; // degrees about the vertical
    bool background{};
};

struct Project {
    Scene scene;
    // Complete editable/display scene. The transactional Scene above owns
    // stable identity and undoable transforms; this snapshot owns the data it
    // deliberately does not duplicate: UVs, draw/material ranges, textures,
    // hierarchy, lights and cameras. Added in project format 6.
    std::optional<PreviewScene> preview_scene;
    std::vector<PreviewSeam> seams;
    std::string
        seam_source; // source geometry fingerprint for automatic mark recovery
    std::map<MaterialId, PbrMaterialDocument> material_documents;
    // Content-addressed opaque volume payloads keep package persistence
    // independent of the selected sparse-volume implementation.
    std::map<std::string, std::vector<std::uint8_t>> volumes;
    std::vector<std::uint8_t> journal;
    // Painted channel stacks, one per painted object.
    std::vector<PaintedTextureSet> painted;
    // Added in project format 12.
    std::optional<ProjectWorld> world;
    // Outliner rows left expanded, by preview object persistent id (format
    // 16). Absent in older projects, which open with nested rows collapsed.
    std::optional<std::vector<std::uint64_t>> outliner_expanded;
    // Whether preview_scene's textures already show every painted stack, as
    // binding them would leave them (format 18). Opening such a project skips
    // the binding, which composites every stack again; otherwise it binds.
    bool painted_bound{};
    // Named blocks at the end of the file (project format 42): the way new
    // data is added from now on. A build that does not know a key skips it
    // and writes it back unchanged when it saves, so a project made by a
    // newer build opens in an older one (42 or later) without losing what
    // that build cannot show. Keys are dotted names ("paint.recent_colors");
    // each block's bytes are its own small format, versioned inside itself
    // if it needs to be.
    std::map<std::string, std::vector<std::uint8_t>, std::less<>> extensions;
};

// --- painted texture export -------------------------------------------------
// The renderer's seven channels, in the renderer's order, spelled for a
// filename. kChannelNames in the viewport is the same list in title case;
// anything that reads an exported set -- Blender, Substance, a render -- keys
// off these.
inline constexpr std::array<const char *, painted_channel_count>
    painted_channel_names{"base_color",
                          "roughness",
                          "metallic",
                          "normal",
                          "height",
                          "emissive",
                          "subsurface",
                          "emission_strength",
                          "subsurface_radius",
                          "subsurface_scale"};

// One channel of a painted stack, flattened and encoded, with the file name it
// belongs under. `png` is a complete PNG file; `path` is set by
// export_painted_textures and empty otherwise.
struct ExportedTexture {
    std::string channel;
    std::filesystem::path path;
    std::vector<std::uint8_t> png;
};

// Flattens the visible layers of one channel exactly as the viewport's GPU
// composite does: layer texels are premultiplied, the layer's opacity scales
// all four components, and each blend mode is the fixed-function equation the
// composite pass uses (over, multiply, add, screen) over a target that starts
// transparent. The CPU twin exists so the export can be pinned by a test with
// no graphics context, and so a stack loaded from a project can be exported
// without opening a session.
[[nodiscard]] PaintedChannel
composite_painted_channel(const PaintedTextureSet &, std::size_t channel);

// Whether every texel of a channel is the same RGBA. A channel nobody painted
// is still the flat constant the session seeded it with, and a flat grey PNG
// is worse than no file: it looks like authored data.
[[nodiscard]] bool painted_channel_is_flat(const PaintedChannel &);

// Encodes RGBA8 as a PNG. Bytes go out exactly as they came in -- base colour
// and emissive hold sRGB-encoded texels and the other four channels hold
// linear ones, which is what every consumer of a PBR set already expects, so
// there is no transfer function to apply here. Do not "fix" this by
// converting: it would double-encode two channels and wrongly encode the other
// four.
[[nodiscard]] std::vector<std::uint8_t>
encode_png_rgba8(std::uint32_t width, std::uint32_t height,
                 std::span<const std::uint8_t> rgba);

// The inverse, for tests and for anything that has to read a written set back.
// Always returns four components per texel; throws if the bytes are not an
// image this build can decode.
[[nodiscard]] std::vector<std::uint8_t>
decode_png_rgba8(std::span<const std::uint8_t> png, std::uint32_t &width,
                 std::uint32_t &height);
// 16-bit RGBA PNG, big-endian samples as PNG stores them.
[[nodiscard]] std::vector<std::uint8_t>
encode_png_rgba16(std::uint32_t width, std::uint32_t height,
                  std::span<const std::uint16_t> rgba);
// Four 16-bit components per texel from any PNG this build decodes; 8-bit
// files are widened.
[[nodiscard]] std::vector<std::uint16_t>
decode_png_rgba16(std::span<const std::uint8_t> png, std::uint32_t &width,
                  std::uint32_t &height);

// Decode a PNG/JPEG/etc. via the same image decoder as paint export, flip it
// so the top of the file is the top of the dab, and build a sculpt alpha.
[[nodiscard]] SculptAlpha
load_sculpt_alpha(std::span<const std::uint8_t> image, float rotation = 0.F,
                  float scale = 1.F, bool follow_stroke = false);
[[nodiscard]] SculptAlpha load_sculpt_alpha(const std::filesystem::path &path,
                                            float rotation = 0.F,
                                            float scale = 1.F,
                                            bool follow_stroke = false);
[[nodiscard]] SculptStencil
load_sculpt_stencil(std::span<const std::uint8_t> image);
[[nodiscard]] SculptStencil
load_sculpt_stencil(const std::filesystem::path &path);

// Composites every channel of `set` and writes the ones that carry painted
// detail to `directory` as `<stem>_<object>_<channel>.png`. Flat channels are
// skipped, so the files that appear are the maps the user actually authored.
// Rows are flipped on the way out: painted channels are GL textures with row 0
// at the bottom, and a PNG is read top row first, the same convention the glTF
// and OBJ importers flip into on the way in. Returns what was written, in
// channel order.
std::vector<ExportedTexture>
export_painted_textures(const std::filesystem::path &directory,
                        const std::string &stem, const PaintedTextureSet &set);

struct ProjectLoadResult {
    Project project;
    bool recovered_from_backup{};
    std::uint32_t source_version{};
};
void save_project_atomic(const std::filesystem::path &, const Project &);
[[nodiscard]] ProjectLoadResult load_project(const std::filesystem::path &);
struct ProjectFormatMigration {
    std::uint32_t version;
    std::string_view change;
};
inline constexpr std::array<ProjectFormatMigration, 42>
    project_format_migrations{{
        {1, "transactional scene"},
        {2, "material documents, volumes, and journal bytes"},
        {3, "painted texture stacks"},
        {4, "authored painted-channel flags"},
        {5, "subsurface painted channel and seam marks"},
        {6, "complete preview scene snapshot"},
        {7, "outliner sibling order"},
        {8, "bounded whole-payload compression frame"},
        {9, "validated content-addressed blob table"},
        {10, "camera display size"},
        {11, "binary mesh geometry blobs"},
        {12, "world settings"},
        {13, "painted stacks shared between objects"},
        {14, "chunked compression past 64 MiB"},
        {15, "zstd chunks, compressed without assembling the payload"},
        {16, "outliner expanded rows"},
        {17, "per-material subsurface weight and radius"},
        {18, "painted stacks recorded as bound to the preview textures"},
        {19, "interchange round trip: object rest matrices, import units, "
             "orthographic aspect, texture samplers"},
        {20, "surface sculpt face sets and hidden triangles per draw"},
        {21, "painted layer masks, fill layers and six more blend modes"},
        {22, "painted layer mask stacks and their paint textures"},
        {23, "16-bit painted normal and height channels"},
        {24, "filter layers"},
        {25, "persistent painted layer ids"},
        {26, "tri-planar fill projection"},
        {27, "painted layer folders"},
        {28, "triangles sculpted by hand per draw"},
        {29, "camera depth of field"},
        {30, "principled BSDF inputs per draw"},
        {31, "named materials shared by draws"},
        {32, "area lights, and soft shadows from point, spot and sun lights"},
        {33, "outliner exclude, selectable, holdout, indirect only and "
             "collection colour tags"},
        {34, "objects linked into further collections, and collection "
             "instances"},
        {35, "object ray visibility"},
        {36, "material volumes"},
        {37, "emission sampling, aperture shape and camera focus objects"},
        {38, "per-object flat shading"},
        {39, "paint stacks remember their high-poly bake source"},
        {40, "draws remember which triangle pairs are quads"},
        {41, "paint layers' per-channel on/off and influence"},
        // The last change older builds cannot skip: from here on new data
        // goes into Project::extensions under a new key, and the version is
        // raised only for a change an older reader must not ignore.
        {42, "named extension blocks that older readers skip and keep"},
    }};
inline constexpr std::uint32_t project_format_version =
    project_format_migrations.back().version;
} // namespace dcc
