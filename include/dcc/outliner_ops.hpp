#pragma once
// The Outliner's edits that need no window: which rows an edit reaches, what a
// copy is called, and what keeps an object still when its parent changes.

#include "dcc/core.hpp"
#include "dcc/preview_io.hpp"

#include <array>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dcc {

// A free name for a copy, as Blender gives one: "Cube", "Cube.001",
// "Cube.002". A name already numbered counts on from its stem.
[[nodiscard]] std::string
outliner_unique_name(const std::string &wanted,
                     std::span<const std::string> taken);

// `object` and everything under it, parents before children.
[[nodiscard]] std::vector<int> outliner_subtree(const PreviewScene &scene,
                                                int object);

// The selection and everything under it.
[[nodiscard]] std::set<int> outliner_hierarchy(const PreviewScene &scene,
                                               const std::set<int> &selected);

// Movable roots of the selection. Selected collections include descendants
// and linked members recursively. Carried children occur only through their
// moving parent; collections, locked and deleted rows are never targets.
[[nodiscard]] std::vector<int>
outliner_transform_targets(const PreviewScene &scene,
                           const std::set<int> &selected,
                           std::span<const char> deleted = {});

// Ctrl+click on an eye: everything hidden but `object`, what holds it and what
// it holds; if that is already so, everything shown. `render` chooses the
// render column. `deleted` rows are left alone.
void outliner_isolate(PreviewScene &scene, int object, bool render,
                      std::span<const char> deleted);

// The tree as the Outliner's filters show it. A row filtered out passes what
// it holds up to what held it. Without `object_children` an object's children
// sit beside it, in the collection. Sorted, a list keeps its collections first
// and orders its objects by name.
struct OutlinerViewOptions {
    bool meshes{true}, lights{true}, cameras{true}, others{true};
    bool object_children{true};
    bool sort_alphabetically{false};
};
struct OutlinerView {
    std::vector<std::vector<int>> children;
    std::vector<int> roots;
    std::vector<int> depth;
};
[[nodiscard]] OutlinerView outliner_view(const PreviewScene &scene,
                                         const OutlinerViewOptions &options);

// Whether a row or anything holding it has a flag set: `exclude`, say.
[[nodiscard]] bool outliner_inherits(const PreviewScene &scene, int object,
                                     bool PreviewObject::*flag);

// The collections holding an object: the nearest up `parent`, then its links.
[[nodiscard]] std::vector<int> outliner_holders(const PreviewScene &scene,
                                                int object);
// Links an object into a collection as well. False if it is there already, or
// the collection is the object or under it.
bool outliner_link(PreviewScene &scene, int object, int collection);
// Takes an object out of a collection. Its primary one gives way to its first
// link; with none left it goes to the Scene Collection.
bool outliner_unlink(PreviewScene &scene, int object, int collection);

// What instances show: each mesh or light and the matrix it is drawn with.
// `models` are column-major, one per object; `skip` rows (deleted, say)
// neither show nor instance. Nested instances are followed, and a cycle is
// stopped.
struct OutlinerInstance {
    int mesh{};
    std::array<float, 16> model{};
    std::uint32_t ray_visibility{kRayAll};
};
[[nodiscard]] std::vector<OutlinerInstance>
outliner_instances(const PreviewScene &scene,
                   std::span<const std::array<float, 16>> models,
                   std::span<const std::uint8_t> skip);

// What nothing uses: materials with no draw, and textures no draw or used
// material binds. `in_use` adds textures known some other way (a node graph).
// What a purge has left blank (no name, no size) is gone and not listed.
struct OutlinerOrphans {
    std::vector<int> materials, textures;
};
[[nodiscard]] OutlinerOrphans
outliner_orphans(const PreviewScene &scene, const std::set<int> &in_use = {});
// Blanks them where they stand, for every index stays good, and returns what
// was there so outliner_restore can put it back.
struct OutlinerPurged {
    std::vector<std::pair<int, PreviewMaterial>> materials;
    std::vector<std::pair<int, PreviewTexture>> textures;
};
[[nodiscard]] OutlinerPurged outliner_purge(PreviewScene &scene,
                                            const OutlinerOrphans &orphans);
void outliner_restore(PreviewScene &scene, OutlinerPurged purged);

// The rows of the Outliner's data modes. `key` names a row for folding and
// tests; object, material and texture say what a click on it reaches.
enum class OutlinerDataMode : std::uint8_t { scenes, blender_file, orphans };
struct OutlinerDataRow {
    std::string key, label, detail;
    int depth{};
    bool folder{};
    int object{-1}, material{-1}, texture{-1};
};
[[nodiscard]] std::vector<OutlinerDataRow>
outliner_data_rows(const PreviewScene &scene, std::span<const char> deleted,
                   OutlinerDataMode mode, const std::set<std::string> &open,
                   const std::set<int> &in_use = {});

// Instances made real, for a file format that has none: each mesh an instance
// shows becomes an object with its own copy of the geometry, and `models`
// grows with it.
void outliner_realize_instances(PreviewScene &scene,
                                std::vector<std::array<float, 16>> &models,
                                std::span<const std::uint8_t> skip);

// The nearest mesh a ray meets, drawn with `models`; -1 for none. `skip` rows
// are looked through. Walks every triangle, so it is for a click, not a frame.
[[nodiscard]] int outliner_pick(const PreviewScene &scene,
                                std::span<const std::array<float, 16>> models,
                                Vec3 origin, Vec3 direction,
                                std::span<const std::uint8_t> skip);

// What outliner_pick finds, with where: the distance along the ray, the
// world point, and the unit normal of the triangle met, facing the ray.
struct OutlinerHit {
    int object{-1};
    float distance{};
    Vec3 point{};
    Vec3 normal{0.F, 1.F, 0.F};
};
[[nodiscard]] std::optional<OutlinerHit>
outliner_ray_hit(const PreviewScene &scene,
                 std::span<const std::array<float, 16>> models, Vec3 origin,
                 Vec3 direction, std::span<const std::uint8_t> skip);

// The transform that, with `pivot` as dcc::Transform's pivot, makes `local`
// (column-major), or nothing when it has shear, which a Transform cannot hold.
[[nodiscard]] std::optional<Transform>
outliner_decompose(const std::array<float, 16> &local, Vec3 pivot);

// Keep an existing local matrix when geometry changes its bounds pivot.
// Rotation and scale retain their exact values; only translation is rebased.
[[nodiscard]] Transform
outliner_rebase_pivot(const Transform &, const std::array<float, 16> &local,
                      Vec3 pivot);

} // namespace dcc
