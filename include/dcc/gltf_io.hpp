#pragma once

#include "dcc/preview_io.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace dcc {

// glTF 2.0 import (.gltf and .glb). Chosen as the richer interchange format
// because its metallic-roughness material maps onto the renderer's channels
// almost exactly, and because Blender, Substance Painter and 3DCoat all export
// it without a bespoke add-on. OBJ stays the dependency-free fallback.
//
// Two conversions are not one-to-one and are done here rather than at the
// shader, so the imported document says what it means:
//   * glTF packs roughness in G and metallic in B of one texture. The renderer
//     binds a texture per channel, so a packed map is split into two.
//   * glTF UV origin is top-left; PreviewTexture stores bottom-left.
//     Images are flipped on decode and UVs are kept verbatim, so the atlas
//     a painter later edits is in the app's own convention.
struct GltfImportOptions {
    // Downscaled with a box filter past this, which the format also caps. The
    // old Blender path forced 1024 square with nearest sampling; both are why
    // an imported map used to come back aliased and stretched.
    std::uint32_t max_texture_dim{4096};
    // Missing normals are generated per-face. Off, a primitive without NORMAL
    // is rejected instead, which is what a pipeline check wants.
    bool generate_missing_normals{true};
};

struct GltfImportReport {
    std::size_t meshes{}, primitives{}, skipped_primitives{}, textures{};
    std::uint64_t texture_bytes{};
    // Non-fatal losses, in file order: unsupported primitive modes, missing
    // UVs, images that failed to decode. Surfaced so an import is never
    // silently lossy.
    std::vector<std::string> warnings;
};

[[nodiscard]] PreviewScene import_gltf(const std::filesystem::path &path,
                                       const GltfImportOptions &options = {},
                                       GltfImportReport *report = nullptr);

// What the viewport knows that the preview snapshot does not.
struct GltfExportOptions {
    // Per object, parallel to PreviewScene::objects: the viewport's model
    // matrix (column-major), which is what the user's moves add on top of the
    // object's rest pose. Empty means identity for every object.
    std::vector<std::array<float, 16>> object_models;
    // Per object: nonzero leaves it out, as the viewport does for a deleted
    // object. Its children attach to its nearest kept ancestor and keep their
    // world placement. Empty means keep everything.
    std::vector<std::uint8_t> excluded;
    // A JSON object written as the document's root "extras", verbatim;
    // empty writes none.
    std::string extras;
};

// Writes a self-contained glTF 2.0 document, in the source file's units when
// the scene came from an import. Each node's matrix is its rest pose with the
// viewport's model on top, relative to its parent, and each mesh is written
// in its node's local space -- so a file that went in with editable node
// transforms comes back out with them, and moves made since are part of them.
// Geometry ownership must be complete and non-overlapping or export fails.
// Material factors, texture roles and sampler state are preserved;
// roughness/metallic are packed into glTF's G/B convention. Height has no
// core glTF channel and is rejected rather than silently lost.
void export_gltf(const std::filesystem::path &path, const PreviewScene &scene,
                 const GltfExportOptions &options = {});

// True when the extension is one import_gltf handles.
[[nodiscard]] bool is_gltf_path(const std::filesystem::path &path);

} // namespace dcc
