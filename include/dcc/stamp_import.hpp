#pragma once
// Kitbash parts: a mesh from any scene file the app opens (glTF, OBJ,
// .blend), made into a reusable voxel stamp, so a horn, an ear or a tooth
// from a downloaded kit is stamped into clay as a captured sculpt is.
#include "dcc/sculpt_shapes.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcc {

// Voxels across a part's longest side when it becomes a stamp: fine enough
// for its shape, within capture_voxel_stamp's million-sample limit for any
// ordinary part.
inline constexpr int kStampImportResolution = 128;

// Every triangle of `mesh`, voxelized so its longest side spans
// `resolution` voxels. Throws when it has no triangles or the stamp would be
// too large to keep.
[[nodiscard]] std::shared_ptr<const VoxelStamp>
voxel_stamp_from_mesh(const Mesh &mesh,
                      int resolution = kStampImportResolution);

// Every visible mesh in the file (its geometry is stored in world space),
// as one stamp. Throws on a file it cannot read or one with no mesh.
[[nodiscard]] std::shared_ptr<const VoxelStamp>
import_voxel_stamp(const std::filesystem::path &path,
                   int resolution = kStampImportResolution);

// Where a stamp came from and on what terms, kept beside its .gvs as a
// small, hand-editable `.credit` text file of `key: value` lines (title,
// author, licence, url, source). A missing file reads as an unknown
// licence.
struct StampCredit {
    std::string title;
    std::string author;
    std::string licence{"Unknown"};
    std::string url;
    std::string source; // the file the part was imported from
    // Whether using it obliges a credit line: any Creative Commons BY
    // licence, and an unknown one (to be safe).
    [[nodiscard]] bool needs_attribution() const;
    bool operator==(const StampCredit &) const = default;
};
// The licences the library offers, in the order a click cycles them.
inline constexpr const char *kStampLicences[]{
    "Unknown",      "Own work",     "CC0-1.0",        "CC-BY-4.0",
    "CC-BY-SA-4.0", "CC-BY-NC-4.0", "CC-BY-NC-SA-4.0"};
// A short badge for a licence: "CC0", "BY", "BY-SA", "BY-NC", "BY-NC-SA",
// "Own", "?" (and the licence itself, cut short, for anything else).
[[nodiscard]] std::string stamp_licence_badge(std::string_view licence);
// One credit as text, and back; unknown keys and `#` lines are ignored.
[[nodiscard]] std::string stamp_credit_text(const StampCredit &credit);
[[nodiscard]] StampCredit parse_stamp_credit(std::string_view text);
// Several, separated by blank lines (a project's record of them).
[[nodiscard]] std::string
stamp_credits_text(std::span<const StampCredit> credits);
[[nodiscard]] std::vector<StampCredit>
parse_stamp_credits(std::string_view text);
// The credits file written beside an export: one readable line each, for
// the stamps whose licence asks for credit.
[[nodiscard]] std::string
stamp_attribution_text(std::span<const StampCredit> credits);
// The sidecar of a library stamp, and writing it.
[[nodiscard]] std::filesystem::path
stamp_credit_path(const std::filesystem::path &gvs);
[[nodiscard]] StampCredit read_stamp_credit(const std::filesystem::path &gvs);
void write_stamp_credit(const std::filesystem::path &gvs,
                        const StampCredit &credit);
// What an imported part's folder says about it: the licence, readme or
// credits files beside it or up to two folders above (as Kenney,
// Quaternius, Poly Haven and Sketchfab downloads ship them). Sketchfab's
// license.txt gives title, author, source and licence; others give at least
// the licence where they name one. `source` is the part's file name.
[[nodiscard]] StampCredit
detect_stamp_credit(const std::filesystem::path &part);
// A licence named in free text, or empty: CC0 and public domain, and the
// Creative Commons BY family, most specific first.
[[nodiscard]] std::string licence_in_text(std::string_view text);

// A stamp library file (.gvs: an encoded SparseVoxelVolume). Throws when
// it is missing, over 64 MB or not a stamp.
[[nodiscard]] std::shared_ptr<const VoxelStamp>
read_voxel_stamp_file(const std::filesystem::path &path);

// The stamp library's picture of a stamp: its solid seen from the front,
// a little from the side and above, lit as clay, framed to fit. `size`
// pixels square, traced at twice that and box-filtered down; RGBA8, rows
// from the bottom up, transparent where nothing is.
[[nodiscard]] std::vector<std::uint8_t>
render_stamp_thumbnail(const VoxelStamp &stamp, int size);

} // namespace dcc
