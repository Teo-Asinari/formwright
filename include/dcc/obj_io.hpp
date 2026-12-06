#pragma once

#include "dcc/core.hpp"
#include "dcc/preview_io.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <istream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcc {

struct ObjLimits {
    // Sized against max_positions rather than picked round: a Blender OBJ runs
    // about 120 bytes per position once vn and f lines are counted, so 64MiB
    // refused a file at ~570k positions -- 14% of the position limit below,
    // which made that limit unreachable and rejected ordinary sculpt exports.
    //
    // This is a ceiling on the document, not on resident memory: both readers
    // now stream, so a file is never held whole. What stays resident is what
    // was parsed out of it, plus one buffer of stream_chunk_bytes.
    std::size_t max_bytes{512U * 1024U * 1024U};
    std::size_t max_positions{4U * 1024U * 1024U};
    std::size_t max_triangles{8U * 1024U * 1024U};
    // Only the preview importer reads the records below; the transactional
    // path still ignores vt/vn/material lines entirely.
    std::size_t max_texcoords{8U * 1024U * 1024U};
    std::size_t max_normals{8U * 1024U * 1024U};
    // One malformed `f` line is otherwise free to name every corner in the
    // file, so the fan triangulation gets an explicit ceiling of its own.
    std::size_t max_face_corners{64U * 1024U};
    std::size_t max_materials{4U * 1024U};
    // A streaming reader holds one record at a time, so this is the ceiling on
    // what a single line may cost. Applied to the in-memory reader as well, so
    // a document parses identically however it arrived. 16MiB is an order of
    // magnitude above the longest legitimate record: an `f` line at the corner
    // limit above, with three six-digit indices per corner, is about 1.3MiB.
    std::size_t max_line_bytes{16U * 1024U * 1024U};
    // How much of a streamed document is buffered at once. Raised to at least
    // 4KiB, because a chunk smaller than a line only costs extra copies.
    std::size_t stream_chunk_bytes{1U * 1024U * 1024U};
    std::size_t max_mtl_bytes{8U * 1024U * 1024U};
    std::uint32_t max_texture_dim{4096};
    // Cumulative decoded texel budget. A material library can name arbitrarily
    // many maps, and each one is up to max_texture_dim^2 * 4 bytes resident.
    std::uint64_t max_texture_bytes{768ULL * 1024ULL * 1024ULL};
};

// The returned command owns all geometry. Applying it through History is
// atomic and gives the import the same journal/undo guarantees as any other
// edit.
[[nodiscard]] Transaction import_obj(std::string_view source, MeshId id,
                                     std::string name,
                                     const ObjLimits &limits = {});
[[nodiscard]] Transaction import_obj_file(const std::filesystem::path &path,
                                          MeshId id, std::string name,
                                          const ObjLimits &limits = {});
// The same reader over a stream, which is how import_obj_file reads a file:
// one stream_chunk_bytes buffer at a time, so a document larger than
// comfortable memory never exists in memory at once. The stream is read to
// exhaustion and is not owned; the caller keeps it alive for the call and
// closes it after.
[[nodiscard]] Transaction import_obj_stream(std::istream &input, MeshId id,
                                            std::string name,
                                            const ObjLimits &limits = {});
[[nodiscard]] std::string export_obj(const Mesh &mesh);
void export_obj_file(const Mesh &mesh, const std::filesystem::path &path);

// Scene objects as OBJ, one `o` per object, positions and normals through
// each object's 4x4 column-major matrix, with UVs. A draw's quad flags
// (PreviewDraw::quad_second) bring its quads back as four-sided faces;
// everything else is triangles. `objects` are indices into scene.objects.
[[nodiscard]] std::string
export_scene_obj(const PreviewScene &scene, std::span<const int> objects,
                 std::span<const std::array<float, 16>> models);

struct ObjImportReport {
    std::size_t positions{}, texcoords{}, normals{}, triangles{};
    std::size_t objects{}, draws{}, materials{}, textures{};
    // Distinct `s <group>` values the file named. Zero when it never said `s`,
    // which is also when the reader falls back to averaging normals
    // everywhere.
    std::size_t smoothing_groups{};
    std::uint64_t texture_bytes{};
    // Non-fatal losses, in file order: an unreadable .mtl, a map that would
    // not decode, a `usemtl` naming a material nobody defined. Surfaced so an
    // import is never silently lossy.
    std::vector<std::string> warnings;
};

// The display path. dcc::Vertex is position+normal only, so UVs and materials
// have nowhere to live in the Transaction above; a PreviewScene has both,
// which is why texturing an OBJ needs this second entry point rather than a
// wider Vertex. Both readers stay: the transactional one carries the undo
// guarantees, this one carries the shading data.
//
// An OBJ corner is a (v, vt, vn) triple and each distinct triple becomes its
// own PreviewVertex. Two triples sharing a position are exactly how the format
// spells a UV seam, so they are deliberately not merged.
//
// Unlike import_gltf this does not frame the result -- callers that want the
// file in view call frame_preview_scene themselves.
[[nodiscard]] PreviewScene
import_obj_preview(const std::filesystem::path &path,
                   const ObjLimits &limits = {},
                   ObjImportReport *report = nullptr);
// Same reader over an in-memory document. `base_dir` is where mtllib and the
// map_* paths resolve from; pass an empty path to skip material loading.
[[nodiscard]] PreviewScene
import_obj_preview_source(std::string_view source,
                          const std::filesystem::path &base_dir,
                          std::string name, const ObjLimits &limits = {},
                          ObjImportReport *report = nullptr);
// Same reader over a stream, buffered a chunk at a time. `.mtl` libraries and
// textures are still read whole -- they are bounded separately by
// max_mtl_bytes and max_texture_bytes -- so it is the geometry document that
// streams.
[[nodiscard]] PreviewScene
import_obj_preview_stream(std::istream &input,
                          const std::filesystem::path &base_dir,
                          std::string name, const ObjLimits &limits = {},
                          ObjImportReport *report = nullptr);

} // namespace dcc
