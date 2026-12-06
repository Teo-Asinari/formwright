// The outliner, object transforms, primitives and deletion.
#include "dcc/outliner_ops.hpp"
#include "dcc/rotation.hpp"
#include "viewport_app.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>

namespace formwright_viewport {

int Viewport::object_count() { return static_cast<int>(scene.objects.size()); }

std::vector<int> Viewport::collection_indices() {
    std::vector<int> result;
    for (std::size_t i = 0; i < scene.objects.size(); ++i)
        if (scene.objects[i].kind == dcc::PreviewNodeKind::collection &&
            (i >= object_deleted.size() || object_deleted[i] == 0))
            result.push_back(static_cast<int>(i));
    return result;
}

int Viewport::list_rows() {
    int w{}, h{};
    drawable_size(w, h);
    static_cast<void>(w);
    return std::max(
        1, static_cast<int>((static_cast<float>(h) - kHeaderH - kFooterH -
                             kStatusH - kWorkspacePanelTop -
                             memory_card_height()) /
                            kRowH));
}

int Viewport::console_nitem() {
    if (console_kind == 1)
        return kShadeCount;
    if (console_kind == 2)
        return static_cast<int>(kChannelCount);
    if (console_kind == 3)
        return static_cast<int>(collection_indices().size()) + 2;
    if (console_kind == 4)
        return 2; // Delete / Cancel
    if (console_kind == 5)
        return static_cast<int>(render_menu.rows().size());
    constexpr int kAddItems = 5;
    return console_page == 0
               ? kAddItems
               : (console_page == 1
                      ? static_cast<int>(dcc::PrimitiveKind::count)
                      : 1);
}

void Viewport::console_rect(float &cx, float &cy, float &cw, float &ch) {
    int w{}, h{};
    drawable_size(w, h);
    cw = kConsoleW;
    ch = 92.F + static_cast<float>(console_nitem()) * 36.F + 40.F;
    cx = (static_cast<float>(w) - cw) * 0.5F;
    cy = (static_cast<float>(h) - kStatusH - ch) * 0.5F;
}

int Viewport::node_depth(int index) {
    if (static_cast<std::size_t>(index) < outliner_depth.size())
        return outliner_depth[static_cast<std::size_t>(index)];
    int depth = 0;
    for (auto p = scene.objects[static_cast<std::size_t>(index)].parent;
         p >= 0 && depth < 64;
         p = scene.objects[static_cast<std::size_t>(p)].parent)
        ++depth;
    return depth;
}

void Viewport::stop_rename() {
    ++outliner_revision;
    renaming = false;
    rename_object = -1;
    rename_material = -1;
    rename_entry.clear();
    rename_all_selected = false;
    if (!searching)
        formwright_sdl::stop_text_input();
}

void Viewport::begin_rename() {
    if (cursor < 0 || cursor >= static_cast<int>(scene.objects.size()))
        return;
    if (object_deleted[static_cast<std::size_t>(cursor)] != 0)
        return;
    renaming = true;
    rename_object = cursor;
    rename_entry = scene.objects[static_cast<std::size_t>(cursor)].name;
    rename_all_selected = false;
    rename_click_at = formwright_sdl::ticks();
    formwright_sdl::start_text_input();
}

void Viewport::commit_rename() {
    const int object = rename_object;
    const int material = rename_material;
    auto typed = rename_entry;
    stop_rename();
    if (material >= 0 &&
        static_cast<std::size_t>(material) < scene.materials.size()) {
        const auto first = typed.find_first_not_of(" \t");
        const auto last = typed.find_last_not_of(" \t");
        typed = first == std::string::npos
                    ? std::string{}
                    : typed.substr(first, last - first + 1);
        auto &m = scene.materials[static_cast<std::size_t>(material)];
        if (typed.empty() || typed == m.name)
            return;
        // Names stay unique, as Blender keeps them: a taken one is numbered.
        const auto old_name = m.name;
        m.name.clear();
        m.name = dcc::unique_material_name(scene, typed);
        // Its surface graph is filed under its name.
        if (const auto doc = surface_docs.find(old_name);
            doc != surface_docs.end()) {
            auto text = std::move(doc->second);
            surface_docs.erase(doc);
            surface_docs[m.name] = std::move(text);
            write_surface_docs();
        }
        material_changed();
        say("Material renamed to " + m.name);
        return;
    }
    if (object < 0 || object >= static_cast<int>(scene.objects.size()))
        return;
    // Trim, because a name that is only spaces is indistinguishable from an
    // empty one in the outliner and the core rejects empty outright.
    const auto first = typed.find_first_not_of(" \t");
    const auto last = typed.find_last_not_of(" \t");
    typed = first == std::string::npos ? std::string{}
                                       : typed.substr(first, last - first + 1);
    if (typed.empty()) {
        say("A name cannot be empty");
        return;
    }
    if (typed == scene.objects[static_cast<std::size_t>(object)].name)
        return;
    const auto id = bridge.id_at(static_cast<std::size_t>(object));
    if (!id) {
        // No transactional identity: rename the display copy so the outliner
        // is still usable, but say that it will not survive.
        scene.objects[static_cast<std::size_t>(object)].name = typed;
        say("Renamed for this session only: object has no journal identity");
        return;
    }
    if (!bridge.commit({{dcc::RenameObject{id, typed}}})) {
        say("Rename rejected: " + bridge.last_error());
        return;
    }
    note_scene_edit();
    sync_from_scene();
    say("Renamed to " + typed);
}

// --- dragging rows ----------------------------------------------------------

std::vector<Viewport::OutlinerPlace> Viewport::outliner_places() const {
    std::vector<OutlinerPlace> places;
    places.reserve(scene.objects.size());
    for (const auto &object : scene.objects)
        places.push_back({object.parent, object.sibling_order,
                          object.hide_viewport, object.hide_render,
                          object.exclude, object.hide_select, object.holdout,
                          object.indirect_only, object.shadow_catcher,
                          object.flat_shading, object.color_tag,
                          object.collections, object.ray_visibility});
    return places;
}

// What a drag carries: the selection in the order it is listed, without
// anything whose ancestor is carried too (it comes along).
std::vector<int> Viewport::outliner_drag_objects() {
    std::vector<int> out;
    std::set<int> seen;
    for (const int object : visible) {
        if (!selected_objects.contains(object) || !seen.insert(object).second)
            continue;
        bool inside = false;
        int guard = 0;
        for (auto p = scene.objects[static_cast<std::size_t>(object)].parent;
             p >= 0 && guard < 64 && !inside;
             p = scene.objects[static_cast<std::size_t>(p)].parent, ++guard)
            inside = selected_objects.contains(p);
        if (!inside)
            out.push_back(object);
    }
    return out;
}

// The middle of a row drops into it; otherwise the line goes
// between rows. Past the last row is the end of the scene root.
void Viewport::aim_outliner_drag(float x, float y) {
    auto &d = outliner_drag;
    d.x = x;
    d.y = y;
    d.parent = d.before = -1;
    d.line_row = d.into_row = -1;
    d.line_depth = 0;
    const auto count = static_cast<int>(visible.size());
    const float local = (y - kWorkspacePanelTop - kHeaderH) / kRowH;
    // On the Scene Collection's row: to the root.
    if (local < 0.F && local >= -1.F && scroll == 0) {
        d.into_scene = true;
        d.valid = !outliner_drag_objects().empty();
        return;
    }
    d.into_scene = false;
    const int row = static_cast<int>(std::floor(local)) + scroll;
    const float within = local - std::floor(local);
    const auto next_sibling = [this](int object) {
        const auto parent =
            scene.objects[static_cast<std::size_t>(object)].parent;
        const auto &list =
            parent < 0 ? outliner_roots
                       : outliner_children[static_cast<std::size_t>(parent)];
        const auto at = std::ranges::find(list, object);
        return at != list.end() && at + 1 != list.end() ? *(at + 1) : -1;
    };
    if (row >= count || count == 0) {
        d.line_row = count;
    } else {
        const int aimed = visible[static_cast<std::size_t>(std::max(row, 0))];
        const auto index = static_cast<std::size_t>(aimed);
        if (within >= 0.25F && within < 0.75F) {
            d.parent = aimed;
            d.into_row = std::max(row, 0);
        } else if (within < 0.5F || row < 0) {
            d.parent = scene.objects[index].parent;
            d.before = aimed;
            d.line_row = std::max(row, 0);
            d.line_depth =
                visible_depth[static_cast<std::size_t>(std::max(row, 0))] + 1;
        } else if (expanded[index] != 0 && !outliner_children[index].empty()) {
            d.parent = aimed;
            d.before = outliner_children[index].front();
            d.line_row = row + 1;
            d.line_depth = visible_depth[static_cast<std::size_t>(row)] + 2;
        } else {
            d.parent = scene.objects[index].parent;
            d.before = next_sibling(aimed);
            d.line_row = row + 1;
            d.line_depth = visible_depth[static_cast<std::size_t>(row)] + 1;
        }
    }
    // Not into what is being carried; and a carried row is no place to land
    // before, so the next one that stays is.
    const auto carried = outliner_drag_objects();
    d.valid = !carried.empty();
    for (int p = d.parent, guard = 0; p >= 0 && guard < 64;
         p = scene.objects[static_cast<std::size_t>(p)].parent, ++guard)
        if (selected_objects.contains(p))
            d.valid = false;
    while (d.before >= 0 && selected_objects.contains(d.before))
        d.before = next_sibling(d.before);
}

void Viewport::outliner_tree_changed() {
    ++outliner_revision;
    rebuild_outliner_tree();
    rebuild_visible();
    models_dirty = true;
    // The fixture revision says the scene changed; hashing it would read every
    // vertex for a change of order.
    refresh_fixtures();
    clamp_outliner();
}

void Viewport::begin_undo_group() {
    if (undo_group_depth++ == 0) {
        undo_kinds.push_back(UndoKind::group_begin);
        redo_kinds.clear();
    }
}

void Viewport::end_undo_group() {
    if (--undo_group_depth > 0)
        return;
    if (!undo_kinds.empty() && undo_kinds.back() == UndoKind::group_begin)
        undo_kinds.pop_back(); // nothing happened
    else
        undo_kinds.push_back(UndoKind::group_end);
}

void Viewport::set_flat_shading(bool on) {
    auto before = outliner_places();
    const auto apply = [&](int object) {
        if (object >= 0 && object < object_count() &&
            scene.objects[static_cast<std::size_t>(object)].type ==
                dcc::PreviewObjectType::mesh)
            scene.objects[static_cast<std::size_t>(object)].flat_shading = on;
    };
    apply(cursor);
    for (const int object : selected_objects)
        apply(object);
    if (outliner_commit(std::move(before)))
        outliner_tree_changed();
    say(on ? "Shade Flat" : "Shade Smooth");
}

bool Viewport::outliner_commit(std::vector<OutlinerPlace> before) {
    ++outliner_revision;
    if (before == outliner_places())
        return false;
    outliner_undo.push_back(std::move(before));
    outliner_redo.clear();
    undo_kinds.push_back(UndoKind::outliner);
    redo_kinds.clear();
    geometry_redo.clear();
    split_redo.clear();
    return true;
}

bool Viewport::outliner_move(const std::vector<int> &carried, int parent,
                             int before) {
    rebuild_models();
    // What an object inherits changes with its parent, so what it holds of
    // its own changes to match: it does not move on screen.
    const Mat4 into =
        parent >= 0 ? object_model[static_cast<std::size_t>(parent)] : Mat4{};
    dcc::Transaction keep;
    for (const int object : carried) {
        const auto index = static_cast<std::size_t>(object);
        const auto from = scene.objects[index].parent;
        const Mat4 now =
            from >= 0 ? object_model[static_cast<std::size_t>(from)] : Mat4{};
        if (now.m == into.m)
            continue;
        const auto local =
            mat4_multiply(inverse_affine(into), object_model[index]);
        const auto pivot = index < object_frames.size()
                               ? object_frames[index].center
                               : dcc::Vec3{};
        const auto held = dcc::outliner_decompose(local.m, pivot);
        const auto id = bridge.id_at(index);
        if (!held || !id) {
            say(scene.objects[index].name +
                " cannot keep its place there; not moved");
            return false;
        }
        keep.commands.emplace_back(dcc::SetObjectTransform{id, *held});
    }
    auto places = outliner_places();
    bool changed = false;
    const bool to_object =
        parent >= 0 && scene.objects[static_cast<std::size_t>(parent)].kind !=
                           dcc::PreviewNodeKind::collection;
    for (const int object : carried) {
        const auto holders = dcc::outliner_holders(scene, object);
        if (!dcc::preview_place(scene, object, parent, before))
            continue;
        changed = true;
        auto &links =
            scene.objects[static_cast<std::size_t>(object)].collections;
        // Parenting keeps its collections; moving is moving.
        links.clear();
        if (to_object)
            for (const int holder : holders)
                static_cast<void>(dcc::outliner_link(scene, object, holder));
    }
    if (!changed || places == outliner_places())
        return false;
    begin_undo_group();
    if (!keep.commands.empty()) {
        if (!bridge.commit(keep)) {
            for (std::size_t i = 0; i < places.size(); ++i) {
                scene.objects[i].parent = places[i].parent;
                scene.objects[i].sibling_order = places[i].order;
                scene.objects[i].collections = places[i].collections;
                scene.objects[i].ray_visibility = places[i].ray_visibility;
            }
            end_undo_group();
            say("Move rejected: " + bridge.last_error());
            return false;
        }
        note_scene_edit();
    }
    outliner_commit(std::move(places));
    end_undo_group();
    if (!keep.commands.empty())
        sync_from_scene();
    if (parent >= 0)
        expanded[static_cast<std::size_t>(parent)] = 1;
    outliner_tree_changed();
    say(parent >= 0 ? "Moved to " +
                          scene.objects[static_cast<std::size_t>(parent)].name
                    : "Moved");
    return true;
}

void Viewport::drop_outliner_drag() {
    const auto &d = outliner_drag;
    static_cast<void>(
        outliner_move(outliner_drag_objects(), d.parent, d.before));
}

void Viewport::step_outliner_history(bool redo) {
    auto &from = redo ? outliner_redo : outliner_undo;
    auto &to = redo ? outliner_undo : outliner_redo;
    if (from.empty())
        return;
    to.push_back(outliner_places());
    const auto &places = from.back();
    // Objects added since keep their place.
    const auto n = std::min(places.size(), scene.objects.size());
    for (std::size_t i = 0; i < n; ++i) {
        scene.objects[i].parent = places[i].parent;
        scene.objects[i].sibling_order = places[i].order;
        scene.objects[i].hide_viewport = places[i].hide_viewport;
        scene.objects[i].hide_render = places[i].hide_render;
        scene.objects[i].exclude = places[i].exclude;
        scene.objects[i].hide_select = places[i].hide_select;
        scene.objects[i].holdout = places[i].holdout;
        scene.objects[i].shadow_catcher = places[i].shadow_catcher;
        scene.objects[i].flat_shading = places[i].flat_shading;
        scene.objects[i].indirect_only = places[i].indirect_only;
        scene.objects[i].color_tag = places[i].color_tag;
        scene.objects[i].collections = places[i].collections;
        scene.objects[i].ray_visibility = places[i].ray_visibility;
    }
    from.pop_back();
    outliner_tree_changed();
}

int Viewport::active_collection_index() const {
    const auto count = static_cast<int>(scene.objects.size());
    if (active_collection < 0 || active_collection >= count)
        return -1;
    int guard = 0;
    for (int walk = active_collection;
         walk >= 0 && walk < count && guard < count;
         walk = scene.objects[static_cast<std::size_t>(walk)].parent, ++guard)
        if (static_cast<std::size_t>(walk) < object_deleted.size() &&
            object_deleted[static_cast<std::size_t>(walk)] != 0)
            return -1;
    return active_collection;
}

// A collection clicked is active; an object clicked makes active what holds
// it.
void Viewport::set_active_collection_from(int object) {
    const auto count = static_cast<int>(scene.objects.size());
    int guard = 0;
    for (int walk = object; walk >= 0 && walk < count && guard < count;
         walk = scene.objects[static_cast<std::size_t>(walk)].parent, ++guard)
        if (scene.objects[static_cast<std::size_t>(walk)].kind ==
            dcc::PreviewNodeKind::collection) {
            active_collection = walk;
            return;
        }
    active_collection = -1;
}

std::vector<Viewport::OutlinerColumn> Viewport::outliner_columns() const {
    std::vector<OutlinerColumn> shown;
    for (std::size_t i = 0; i < outliner_shown_columns.size(); ++i)
        if (outliner_shown_columns[i])
            shown.push_back(static_cast<OutlinerColumn>(i));
    return shown;
}

// Where the columns begin, counted from the outliner's own left edge.
float Viewport::outliner_columns_left() const {
    const auto count = std::ranges::count(outliner_shown_columns, true);
    return outliner_width - 16.F - static_cast<float>(count) * kOutlinerColumn;
}

bool &Viewport::outliner_column_flag(dcc::PreviewObject &node,
                                     OutlinerColumn column) {
    switch (column) {
    case OutlinerColumn::exclude:
        return node.exclude;
    case OutlinerColumn::select:
        return node.hide_select;
    case OutlinerColumn::camera:
        return node.hide_render;
    case OutlinerColumn::holdout:
        return node.holdout;
    case OutlinerColumn::indirect:
        return node.indirect_only;
    default:
        return node.hide_viewport;
    }
}

void Viewport::outliner_column_click(int clicked, OutlinerColumn column,
                                     std::uint32_t mods) {
    auto &node = scene.objects[static_cast<std::size_t>(clicked)];
    // Excluding is for collections, as Blender has it.
    if (column == OutlinerColumn::exclude &&
        node.kind != dcc::PreviewNodeKind::collection)
        return;
    auto before = outliner_places();
    const bool on = outliner_column_flag(node, column);
    const bool eyes =
        column == OutlinerColumn::eye || column == OutlinerColumn::camera;
    if ((mods & KMOD_CTRL) != 0 && eyes) {
        dcc::outliner_isolate(scene, clicked, column == OutlinerColumn::camera,
                              object_deleted);
    } else if ((mods & KMOD_SHIFT) != 0) {
        for (const int object : dcc::outliner_subtree(scene, clicked))
            outliner_column_flag(
                scene.objects[static_cast<std::size_t>(object)], column) = !on;
    } else if (selected_objects.contains(clicked) &&
               column != OutlinerColumn::exclude) {
        for (const int object : selected_objects)
            outliner_column_flag(
                scene.objects[static_cast<std::size_t>(object)], column) = !on;
    } else {
        outliner_column_flag(node, column) = !on;
    }
    outliner_commit(std::move(before));
    models_dirty = true;
}

void Viewport::add_collection_instance(int collection) {
    if (collection < 0 || collection >= object_count())
        return;
    std::vector<std::string> taken;
    for (std::size_t i = 0; i < scene.objects.size(); ++i)
        if (object_deleted[i] == 0)
            taken.push_back(scene.objects[i].name);
    const auto name = dcc::outliner_unique_name(
        scene.objects[static_cast<std::size_t>(collection)].name, taken);
    scene.objects.push_back({name, 0, 0, -1, dcc::PreviewNodeKind::object,
                             dcc::PreviewObjectType::empty, false, false});
    scene.objects.back().instance_of = collection;
    object_frames.resize(scene.objects.size());
    static_cast<void>(register_new_object(name));
    outliner_tree_changed();
    say("Instance of " +
        scene.objects[static_cast<std::size_t>(collection)].name + " added");
}

void Viewport::unlink_from_collection(int object, int collection) {
    auto before = outliner_places();
    if (dcc::outliner_unlink(scene, object, collection)) {
        outliner_commit(std::move(before));
        outliner_tree_changed();
        say("Unlinked from " +
            scene.objects[static_cast<std::size_t>(collection)].name);
    } else {
        say("It follows its parent there; move it to unlink it");
    }
}

// Textures a Surface graph names ("#3") are in use though nothing binds them.
std::set<int> Viewport::textures_in_graphs() const {
    std::set<int> used;
    for (const auto &[name, doc] : surface_docs)
        for (auto at = doc.find("\"#"); at != std::string::npos;
             at = doc.find("\"#", at + 2))
            used.insert(std::atoi(doc.c_str() + at + 2));
    return used;
}

void Viewport::purge_orphans() {
    const auto orphans = dcc::outliner_orphans(scene, textures_in_graphs());
    if (orphans.materials.empty() && orphans.textures.empty()) {
        say("Nothing to purge");
        return;
    }
    const auto material_count = orphans.materials.size();
    const auto texture_count = orphans.textures.size();
    purge_undo.push_back(dcc::outliner_purge(scene, orphans));
    purge_redo.clear();
    undo_kinds.push_back(UndoKind::purge);
    redo_kinds.clear();
    refresh_preview_textures();
    ++outliner_revision;
    say("Purged " + std::to_string(material_count) + " materials, " +
        std::to_string(texture_count) + " textures   Ctrl+Z undoes");
}

void Viewport::step_purge(bool redo) {
    if (redo) {
        if (purge_redo.empty())
            return;
        // The same blanks again: what restoring brought back.
        dcc::OutlinerOrphans orphans;
        for (const auto &entry : purge_redo.back().materials)
            orphans.materials.push_back(entry.first);
        for (const auto &entry : purge_redo.back().textures)
            orphans.textures.push_back(entry.first);
        purge_redo.pop_back();
        purge_undo.push_back(dcc::outliner_purge(scene, orphans));
    } else {
        if (purge_undo.empty())
            return;
        // Only what it says is kept for redo: the indices, with blanks.
        dcc::OutlinerPurged indices;
        for (const auto &entry : purge_undo.back().materials)
            indices.materials.emplace_back(entry.first,
                                           dcc::PreviewMaterial{});
        for (const auto &entry : purge_undo.back().textures)
            indices.textures.emplace_back(entry.first, dcc::PreviewTexture{});
        dcc::outliner_restore(scene, std::move(purge_undo.back()));
        purge_undo.pop_back();
        purge_redo.push_back(std::move(indices));
    }
    ++outliner_revision;
    refresh_preview_textures();
}

void Viewport::press_pane_row(int object) {
    const auto now = formwright_sdl::ticks();
    const bool twice =
        pane_drag.last_click == object && now - pane_drag.last_click_at < 500;
    select_from_pane(object);
    pane_drag.last_click = twice ? -1 : object;
    pane_drag.last_click_at = now;
    if (twice) {
        begin_rename();
        return;
    }
    pane_drag.object = object;
    pane_drag.y = workspace_pointer[1];
    pane_drag.moved = false;
}

// A row of the second Outliner carried onto another parents to it; onto its
// blank space, to the Scene Collection.
bool Viewport::pane_drag_event(const SDL_Event &event, float x, float y) {
    if (pane_drag.object < 0)
        return false;
    if (event.type == SDL_MOUSEMOTION) {
        pane_drag.moved = pane_drag.moved || std::abs(y - pane_drag.y) > 5.F;
        return pane_drag.moved;
    }
    if (event.type != SDL_MOUSEBUTTONUP ||
        event.button.button != SDL_BUTTON_LEFT)
        return false;
    const int object = pane_drag.object;
    const bool moved = pane_drag.moved;
    pane_drag.object = -1;
    pane_drag.moved = false;
    if (!moved)
        return false;
    // The middle of a row parents to it; its top or bottom edge places the
    // object beside it.
    int onto = -1, before = -1;
    bool beside = false;
    for (const auto &[row, area] : pane_row_boxes)
        if (x >= area[0] && x < area[0] + area[2] && y >= area[1] &&
            y < area[1] + area[3]) {
            const float within = (y - area[1]) / area[3];
            beside = within < 0.25F || within >= 0.75F;
            onto = row;
            if (within < 0.25F) {
                before = row;
            } else if (within >= 0.75F) {
                const auto tree = dcc::preview_outliner(scene);
                const auto parent =
                    scene.objects[static_cast<std::size_t>(row)].parent;
                const auto &list =
                    parent < 0
                        ? tree.roots
                        : tree.children[static_cast<std::size_t>(parent)];
                const auto at = std::ranges::find(list, row);
                if (at != list.end() && at + 1 != list.end())
                    before = *(at + 1);
                if (before == object)
                    before = at + 2 < list.end() ? *(at + 2) : -1;
            }
        }
    const auto own = dcc::outliner_subtree(scene, object);
    if (std::ranges::find(own, onto) != own.end()) {
        say("Cannot move an item inside itself");
        return true;
    }
    if (beside)
        static_cast<void>(outliner_move(
            {object}, scene.objects[static_cast<std::size_t>(onto)].parent,
            before));
    else
        static_cast<void>(outliner_move({object}, onto, -1));
    return true;
}

void Viewport::select_from_pane(int object) {
    if (object < 0 || object >= object_count())
        return;
    selected_objects.clear();
    selected_objects.insert(object);
    cursor = object;
    set_active_collection_from(object);
    reveal(object);
}

// A click in the view selects what is under it, unless it is not selectable;
// on nothing it clears the selection, as Blender's does. Ctrl adds or removes.
void Viewport::pick_in_view(int mx, int my, std::uint32_t mods) {
    if (models_dirty)
        rebuild_models();
    dcc::Vec3 origin{}, direction{};
    pointer_ray(mx, my, origin, direction);
    std::vector<std::array<float, 16>> models(scene.objects.size());
    std::vector<std::uint8_t> skip(scene.objects.size(), 0);
    for (std::size_t i = 0; i < scene.objects.size(); ++i) {
        if (i < object_model.size())
            models[i] = object_model[i].m;
        skip[i] =
            dcc::preview_object_hidden(scene.objects, static_cast<int>(i),
                                       false, object_deleted) ||
            dcc::outliner_inherits(scene, static_cast<int>(i),
                                   &dcc::PreviewObject::hide_select);
    }
    const int hit = dcc::outliner_pick(scene, models, origin, direction, skip);
    if ((mods & KMOD_CTRL) != 0) {
        if (hit >= 0 && !selected_objects.erase(hit)) {
            selected_objects.insert(hit);
            cursor = hit;
        }
        return;
    }
    selected_objects.clear();
    if (hit >= 0)
        select_from_pane(hit);
}

void Viewport::set_color_tag(std::uint8_t tag) {
    auto before = outliner_places();
    for (const int object : selected_objects)
        if (scene.objects[static_cast<std::size_t>(object)].kind ==
            dcc::PreviewNodeKind::collection)
            scene.objects[static_cast<std::size_t>(object)].color_tag = tag;
    outliner_commit(std::move(before));
}

void Viewport::select_hierarchy() {
    const auto chosen = selected_objects;
    selected_objects = dcc::outliner_hierarchy(scene, selected_objects);
    for (auto i = selected_objects.begin(); i != selected_objects.end();)
        i = object_deleted[static_cast<std::size_t>(*i)] != 0 ||
                    (!chosen.contains(*i) &&
                     dcc::outliner_inherits(scene, *i,
                                            &dcc::PreviewObject::hide_select))
                ? selected_objects.erase(i)
                : std::next(i);
}

void Viewport::hide_selection(bool others) {
    auto before = outliner_places();
    if (others) {
        // What holds or is held by the selection stays, or nothing would show.
        std::set<int> keep = dcc::outliner_hierarchy(scene, selected_objects);
        for (const int object : selected_objects) {
            int guard = 0;
            for (auto up =
                     scene.objects[static_cast<std::size_t>(object)].parent;
                 up >= 0 && guard < object_count();
                 up = scene.objects[static_cast<std::size_t>(up)].parent,
                      ++guard)
                keep.insert(up);
        }
        for (int i = 0; i < object_count(); ++i)
            if (!keep.contains(i))
                scene.objects[static_cast<std::size_t>(i)].hide_viewport =
                    true;
    } else {
        for (const int object : selected_objects)
            scene.objects[static_cast<std::size_t>(object)].hide_viewport =
                true;
    }
    outliner_commit(std::move(before));
    models_dirty = true;
}

void Viewport::reveal_all() {
    auto before = outliner_places();
    for (auto &object : scene.objects)
        object.hide_viewport = false;
    outliner_commit(std::move(before));
    models_dirty = true;
}

// The Outliner's selection and visibility keys, in Object mode. False leaves
// the key for what else it means.
bool Viewport::outliner_key(SDL_Keycode key, bool ctrl, bool shift, bool alt) {
    if (sculpt_on || paint.painting() || edit_mode || mesh_edit)
        return false;
    // Bulk selection passes over what is not selectable.
    const auto bulk = [this](int i) {
        return object_deleted[static_cast<std::size_t>(i)] == 0 &&
               !dcc::outliner_inherits(scene, i,
                                       &dcc::PreviewObject::hide_select);
    };
    if (key == SDLK_a && !ctrl && !shift && !alt) {
        selected_objects.clear();
        for (int i = 0; i < object_count(); ++i)
            if (bulk(i))
                selected_objects.insert(i);
    } else if (key == SDLK_a && alt && !ctrl && !shift) {
        selected_objects.clear();
    } else if (key == SDLK_i && ctrl && !shift && !alt) {
        std::set<int> inverted;
        for (int i = 0; i < object_count(); ++i)
            if (bulk(i) && !selected_objects.contains(i))
                inverted.insert(i);
        selected_objects = std::move(inverted);
    } else if (key == SDLK_a && ctrl && shift && !alt) {
        select_hierarchy();
    } else if (key == SDLK_h && ctrl && !alt) {
        hide_selection(shift);
    } else if (key == SDLK_h && alt && !ctrl && !shift) {
        reveal_all();
    } else if (key == SDLK_m && ctrl && shift && !alt) {
        console_open = true;
        console_kind = 3;
        console_link = true;
        console_page = 0;
        console_sel = 0;
    } else {
        return false;
    }
    return true;
}

void Viewport::update_outliner_box() {
    const auto &box = outliner_box;
    const auto row_at = [this](float y) {
        return static_cast<int>(
                   std::floor((y - kWorkspacePanelTop - kHeaderH) / kRowH)) +
               scroll;
    };
    const auto count = static_cast<int>(visible.size());
    const int a = std::clamp(row_at(std::min(box.y0, box.y)), 0, count);
    const int b = std::clamp(row_at(std::max(box.y0, box.y)), -1, count - 1);
    selected_objects = box.base;
    for (int row = a; row <= b; ++row)
        if (const int object = visible[static_cast<std::size_t>(row)];
            !dcc::outliner_inherits(scene, object,
                                    &dcc::PreviewObject::hide_select))
            selected_objects.insert(object);
}

// --- copies -----------------------------------------------------------------

std::vector<Viewport::OutlinerClipNode> Viewport::outliner_clip_selection() {
    std::vector<OutlinerClipNode> clip;
    rebuild_models();
    const auto gone = [this](int object) {
        return object_deleted[static_cast<std::size_t>(object)] != 0;
    };
    for (const int root : selected_objects) {
        if (gone(root))
            continue;
        // Under something else that is selected, it comes along with that.
        bool inside = false;
        int guard = 0;
        for (auto up = scene.objects[static_cast<std::size_t>(root)].parent;
             up >= 0 && guard < object_count() && !inside;
             up = scene.objects[static_cast<std::size_t>(up)].parent, ++guard)
            inside = selected_objects.contains(up);
        if (inside)
            continue;
        std::map<int, int> placed;
        for (const int object : dcc::outliner_subtree(scene, root)) {
            const auto index = static_cast<std::size_t>(object);
            const auto parent = scene.objects[index].parent;
            if (gone(object) || (object != root && !placed.contains(parent)))
                continue;
            OutlinerClipNode node;
            node.object = scene.objects[index];
            node.source_parent = parent;
            node.parent = object == root ? -1 : placed[parent];
            node.xform = object_xform[index];
            if (parent >= 0)
                node.parent_model =
                    object_model[static_cast<std::size_t>(parent)];
            const auto first =
                static_cast<std::size_t>(node.object.first_draw);
            const auto last =
                std::min(first + node.object.draw_count, scene.draws.size());
            // Each copy has vertices of its own, so a sculpt of one is not a
            // sculpt of the other.
            std::uint32_t low = std::numeric_limits<std::uint32_t>::max(),
                          high = 0;
            for (std::size_t d = first; d < last; ++d) {
                const auto &draw = scene.draws[d];
                const auto end = std::min<std::size_t>(
                    std::size_t{draw.first_index} + draw.index_count,
                    scene.indices.size());
                for (auto i = std::size_t{draw.first_index}; i < end; ++i) {
                    low = std::min(low, scene.indices[i]);
                    high = std::max(high, scene.indices[i]);
                }
            }
            if (low <= high && high < scene.vertices.size()) {
                node.part.vertices.assign(scene.vertices.begin() + low,
                                          scene.vertices.begin() + high + 1);
                if (dcc::has_vertex_materials(scene))
                    node.part.vertex_materials.assign(
                        scene.vertex_materials.begin() + low,
                        scene.vertex_materials.begin() + high + 1);
                for (std::size_t d = first; d < last; ++d) {
                    auto draw = scene.draws[d];
                    const auto start = draw.first_index;
                    const auto end = std::min<std::size_t>(
                        std::size_t{start} + draw.index_count,
                        scene.indices.size());
                    draw.first_index =
                        static_cast<std::uint32_t>(node.part.indices.size());
                    for (auto i = std::size_t{start}; i < end; ++i)
                        node.part.indices.push_back(scene.indices[i] - low);
                    node.part.draws.push_back(std::move(draw));
                }
            }
            if (const auto light = dcc::preview_component_index(
                    scene.objects, object, dcc::PreviewObjectType::light);
                light >= 0 &&
                static_cast<std::size_t>(light) < scene.lights.size())
                node.light = scene.lights[static_cast<std::size_t>(light)];
            if (const auto camera = dcc::preview_component_index(
                    scene.objects, object, dcc::PreviewObjectType::camera);
                camera >= 0 &&
                static_cast<std::size_t>(camera) < scene.cameras.size())
                node.camera = scene.cameras[static_cast<std::size_t>(camera)];
            placed[object] = static_cast<int>(clip.size());
            clip.push_back(std::move(node));
        }
    }
    return clip;
}

bool Viewport::outliner_paste(const std::vector<OutlinerClipNode> &clip,
                              bool beside) {
    if (clip.empty())
        return false;
    const auto lights = std::ranges::count_if(
        clip, [](const auto &node) { return node.light.has_value(); });
    if (scene.lights.size() + static_cast<std::size_t>(lights) > 8) {
        say("The viewport supports up to 8 lights; nothing added");
        return false;
    }
    rebuild_models();
    std::vector<std::string> taken;
    for (std::size_t i = 0; i < scene.objects.size(); ++i)
        if (object_deleted[i] == 0)
            taken.push_back(scene.objects[i].name);
    const int active = active_collection_index();
    std::vector<int> made;
    std::set<int> roots;
    begin_undo_group();
    for (const auto &node : clip) {
        auto object = node.object;
        object.first_draw = object.draw_count = 0;
        object.persistent_id = 0;
        // Links name this scene's collections as they stood: a paste elsewhere
        // goes where it is put.
        if (!beside)
            object.collections.clear();
        object.name = dcc::outliner_unique_name(node.object.name, taken);
        taken.push_back(object.name);
        const auto valid = [this](int parent) {
            return parent >= 0 && parent < object_count() &&
                   object_deleted[static_cast<std::size_t>(parent)] == 0;
        };
        object.parent =
            node.parent >= 0
                ? made[static_cast<std::size_t>(node.parent)]
                : (beside && valid(node.source_parent) ? node.source_parent
                   : beside                            ? -1
                                                       : active);
        scene.objects.push_back(std::move(object));
        const int index = object_count() - 1;
        if (node.light)
            scene.lights.push_back(*node.light);
        if (node.camera)
            scene.cameras.push_back(*node.camera);
        GeometryMark mark{};
        bool mark_valid = false;
        if (!node.part.draws.empty())
            static_cast<void>(write_object_geometry(index, node.part, mark,
                                                    mark_valid, false));
        object_frames.resize(scene.objects.size());
        auto xform = node.xform;
        const auto parent =
            scene.objects[static_cast<std::size_t>(index)].parent;
        if (node.parent < 0) {
            // A root keeps its place on screen under its new parent.
            const Mat4 into =
                parent >= 0 && parent < index
                    ? object_model[static_cast<std::size_t>(parent)]
                    : Mat4{};
            if (into.m != node.parent_model.m) {
                const auto pivot =
                    object_frames[static_cast<std::size_t>(index)].center;
                const auto local = mat4_multiply(
                    inverse_affine(into),
                    mat4_multiply(node.parent_model,
                                  local_matrix(node.xform, pivot)));
                if (const auto held = dcc::outliner_decompose(local.m, pivot))
                    xform = *held;
            }
            roots.insert(index);
        }
        static_cast<void>(register_new_object(
            scene.objects[static_cast<std::size_t>(index)].name, &xform, true,
            true));
        made.push_back(index);
    }
    end_undo_group();
    sync_from_scene();
    light_count =
        static_cast<int>(std::min<std::size_t>(scene.lights.size(), 8));
    selected_objects = roots;
    cursor = *roots.begin();
    outliner_tree_changed();
    reveal(cursor);
    models_dirty = true;
    return true;
}

void Viewport::duplicate_selection() {
    if (sculpt_on || paint.painting() || edit_mode || mesh_edit) {
        say("Return to Object mode to duplicate");
        return;
    }
    const auto count = selected_objects.size();
    if (outliner_paste(outliner_clip_selection(), true))
        say(std::to_string(count) + " duplicated   Ctrl+Z undoes");
    else if (count == 0)
        say("Nothing selected to duplicate");
}

void Viewport::copy_selection() {
    if (sculpt_on || paint.painting() || edit_mode || mesh_edit)
        return;
    outliner_clipboard = outliner_clip_selection();
    say(outliner_clipboard.empty()
            ? "Nothing selected to copy"
            : std::to_string(outliner_clipboard.size()) + " copied");
}

void Viewport::paste_clipboard() {
    if (sculpt_on || paint.painting() || edit_mode || mesh_edit) {
        say("Return to Object mode to paste");
        return;
    }
    if (outliner_clipboard.empty()) {
        say("Nothing copied to paste");
        return;
    }
    if (outliner_paste(outliner_clipboard, false))
        say(std::to_string(outliner_clipboard.size()) +
            " pasted   Ctrl+Z undoes");
}

// Takes the mouse while a press on a row is held: past a few pixels it is a
// drag; released before that it was a click. Escape cancels. A press anywhere
// finishes a rename in progress, as Blender does, except one on the name being
// edited: soon after the last it selects the whole name, later it deselects.
bool Viewport::outliner_drag_event(const SDL_Event &event) {
    if (event.type == SDL_MOUSEBUTTONDOWN && renaming && rename_object >= 0) {
        int mx{}, my{};
        scale_mouse(formwright_sdl::button_x(event),
                    formwright_sdl::button_y(event), mx, my);
        const float left = outliner_x(ui_screen()[0]);
        const float top =
            kWorkspacePanelTop + kHeaderH +
            static_cast<float>(visible_index(rename_object) - scroll) * kRowH;
        const auto x = static_cast<float>(mx), y = static_cast<float>(my);
        if (event.button.button == SDL_BUTTON_LEFT && x >= left &&
            x < left + outliner_columns_left() && y >= top &&
            y < top + kRowH) {
            const auto now = formwright_sdl::ticks();
            rename_all_selected = now - rename_click_at < 500;
            rename_click_at = now;
            return true;
        }
        commit_rename();
    }
    auto &box = outliner_box;
    if (box.pending) {
        if (event.type == SDL_MOUSEMOTION) {
            int mx{}, my{};
            scale_mouse(formwright_sdl::motion_x(event),
                        formwright_sdl::motion_y(event), mx, my);
            box.x = static_cast<float>(mx);
            box.y = static_cast<float>(my);
            box.active =
                box.active ||
                std::abs(box.x - box.x0) + std::abs(box.y - box.y0) >= 5.F;
            if (box.active)
                update_outliner_box();
            return true;
        }
        if (event.type == SDL_MOUSEBUTTONUP &&
            event.button.button == SDL_BUTTON_LEFT) {
            if (!box.active && !box.extend)
                selected_objects.clear();
            box = {};
            return true;
        }
    }
    auto &d = outliner_drag;
    if (!d.pressed)
        return false;
    if (event.type == SDL_KEYDOWN &&
        formwright_sdl::key_sym(event) == SDLK_ESCAPE) {
        d = {};
        say("Move cancelled");
        return true;
    }
    if (event.type == SDL_MOUSEMOTION) {
        int mx{}, my{};
        scale_mouse(formwright_sdl::motion_x(event),
                    formwright_sdl::motion_y(event), mx, my);
        const auto x = static_cast<float>(mx), y = static_cast<float>(my);
        if (!d.moved &&
            std::abs(x - d.press_x) + std::abs(y - d.press_y) < 5.F)
            return true;
        // From the blank part of a row past its name, a drag is a box.
        if (!d.moved) {
            const auto index = static_cast<std::size_t>(d.object);
            const float name_end =
                outliner_x(ui_screen()[0]) + kTreePad +
                static_cast<float>(node_depth(d.object) + 1) * kDepthStep +
                kChevSlot + kChevIconGap + kTypeIcon + 10.F +
                text_width(scene.objects[index].name, 0.8F) + 8.F;
            if (d.press_x > name_end) {
                box = {};
                box.pending = box.active = true;
                box.x0 = d.press_x;
                box.y0 = d.press_y;
                box.x = x;
                box.y = y;
                d = {};
                update_outliner_box();
                return true;
            }
        }
        if (!d.moved && !selected_objects.contains(d.object)) {
            selected_objects.clear();
            selected_objects.insert(d.object);
        }
        d.moved = true;
        // Near the list's ends it scrolls.
        const float bottom = ui_screen()[1] - kStatusH;
        if (y < kWorkspacePanelTop + kHeaderH + 8.F && scroll > 0)
            --scroll;
        else if (y > bottom - 8.F &&
                 scroll + list_rows() < static_cast<int>(visible.size()))
            ++scroll;
        rebuild_visible();
        aim_outliner_drag(x, y);
        return true;
    }
    if (event.type == SDL_MOUSEBUTTONUP &&
        event.button.button == SDL_BUTTON_LEFT) {
        if (d.moved) {
            if (d.valid && d.into_scene) {
                d.parent = d.before = -1;
                drop_outliner_drag();
            } else if (d.valid)
                drop_outliner_drag();
            else
                say("Cannot move an item inside itself");
            outliner_click_object = -1;
        } else if (d.narrow) {
            selected_objects.clear();
            selected_objects.insert(d.object);
        }
        d = {};
        return true;
    }
    return false;
}

void Viewport::rebuild_visible() {
    visible.clear();
    visible_depth.clear();
    visible_holder.clear();
    visible_slot.clear();
    visible_kind.clear();
    // While a search is active the tree is filtered to matches and the
    // collections needed to reach them, so `/` surfaces every hit at once
    // instead of only moving the cursor to one of them.
    const bool filtering = searching && !query.empty();
    std::vector<char> keep;
    if (filtering) {
        const auto needle = ascii_lower(query);
        const auto n = scene.objects.size();
        keep.assign(n, 0);
        for (std::size_t i = 0; i < n; ++i)
            if (ascii_lower(scene.objects[i].name).find(needle) !=
                std::string::npos)
                keep[i] = 1;
        for (std::size_t i = 0; i < n; ++i) {
            if ((keep[i] & 1) == 0)
                continue;
            int guard = 0;
            for (auto p = scene.objects[i].parent; p >= 0 && guard < 64;
                 p = scene.objects[static_cast<std::size_t>(p)].parent,
                      ++guard)
                keep[static_cast<std::size_t>(p)] =
                    static_cast<char>(keep[static_cast<std::size_t>(p)] | 2);
        }
    }
    const bool lifted = !outliner_filter.object_children ||
                        !outliner_filter.meshes || !outliner_filter.lights ||
                        !outliner_filter.cameras || !outliner_filter.others;
    const auto add_row = [&](int index, int depth, int holder,
                             std::uint8_t kind, int slot) {
        visible.push_back(index);
        visible_depth.push_back(depth);
        visible_holder.push_back(holder);
        visible_kind.push_back(kind);
        visible_slot.push_back(slot);
    };
    auto walk = [&](auto &self, int index, int depth, int holder) -> void {
        const auto i = static_cast<std::size_t>(index);
        if (filtering && keep[i] == 0)
            return;
        // A deleted object is gone, not hidden, so it gets no row. Its subtree
        // goes with it: the renderer already skips a draw whose ancestor is
        // deleted, so a child left listed here would be a row for something
        // that cannot be seen or selected.
        if (i < object_deleted.size() && object_deleted[i] != 0)
            return;
        // Filters can lift a row out from under a deleted parent.
        if (lifted)
            for (int p = scene.objects[i].parent, guard = 0;
                 p >= 0 && guard < 64;
                 p = scene.objects[static_cast<std::size_t>(p)].parent,
                     ++guard)
                if (static_cast<std::size_t>(p) < object_deleted.size() &&
                    object_deleted[static_cast<std::size_t>(p)] != 0)
                    return;
        add_row(index, depth, holder, 0, 0);
        // What a mesh is made of, while its row is open.
        if (outliner_show_contents && !filtering &&
            contents_open.contains(index) &&
            scene.objects[i].kind == dcc::PreviewNodeKind::object &&
            scene.objects[i].type == dcc::PreviewObjectType::mesh) {
            add_row(index, depth + 1, index, 1, 0);
            for (std::uint32_t d = 0; d < scene.objects[i].draw_count; ++d)
                add_row(index, depth + 1, index, 2, static_cast<int>(d));
        }
        // Ancestors of a match open regardless of fold state; a leaf that only
        // matches itself stays closed so its unrelated children stay hidden.
        const bool open = filtering ? (keep[i] & 2) != 0 : expanded[i] != 0;
        if (open)
            for (int child : outliner_children[i])
                self(self, child, depth + 1, index);
    };
    for (int root : outliner_roots)
        walk(walk, root, 0, -1);
}

void Viewport::rebuild_outliner_tree() {
    auto view = dcc::outliner_view(scene, outliner_filter);
    outliner_children = std::move(view.children);
    outliner_roots = std::move(view.roots);
    outliner_depth = std::move(view.depth);
}

std::string Viewport::outliner_row_label(int row) const {
    const auto r = static_cast<std::size_t>(row);
    const auto &node = scene.objects[static_cast<std::size_t>(visible[r])];
    if (visible_kind[r] == 1) {
        std::size_t triangles = 0;
        for (std::uint32_t d = 0; d < node.draw_count; ++d)
            if (node.first_draw + d < scene.draws.size())
                triangles += scene.draws[node.first_draw + d].index_count / 3;
        return "Mesh   " + format_count(triangles) + " tris";
    }
    if (visible_kind[r] == 2) {
        const auto di = std::size_t{node.first_draw} +
                        static_cast<std::size_t>(visible_slot[r]);
        if (di < scene.draws.size()) {
            const auto material = scene.draws[di].material;
            if (material >= 0 &&
                static_cast<std::size_t>(material) < scene.materials.size())
                return scene.materials[static_cast<std::size_t>(material)]
                    .name;
        }
        return "Material " + std::to_string(visible_slot[r] + 1);
    }
    return node.name;
}

int Viewport::visible_index(int object) {
    if (object == cursor && outliner_cursor_row >= 0 &&
        outliner_cursor_row < static_cast<int>(visible.size()) &&
        visible[static_cast<std::size_t>(outliner_cursor_row)] == object &&
        visible_kind[static_cast<std::size_t>(outliner_cursor_row)] == 0)
        return outliner_cursor_row;
    for (int i = 0; i < static_cast<int>(visible.size()); ++i)
        if (visible[static_cast<std::size_t>(i)] == object)
            return i;
    return 0;
}

void Viewport::clamp_outliner() {
    rebuild_visible();
    const int n = static_cast<int>(visible.size());
    if (n <= 0) {
        cursor = 0;
        scroll = 0;
        return;
    }
    if (visible_index(cursor) == 0 &&
        (visible.empty() || visible[0] != cursor))
        cursor = visible[0];
    bool shown = false;
    for (int id : visible)
        if (id == cursor)
            shown = true;
    if (!shown)
        cursor = visible[0];
    const int vis = visible_index(cursor);
    const int rows = list_rows();
    if (vis < scroll)
        scroll = vis;
    if (vis >= scroll + rows)
        scroll = vis - rows + 1;
    scroll = std::clamp(scroll, 0, std::max(0, n - rows));
}

bool Viewport::name_matches(int index) {
    if (query.empty() || index < 0 || index >= object_count())
        return false;
    return ascii_lower(scene.objects[static_cast<std::size_t>(index)].name)
               .find(ascii_lower(query)) != std::string::npos;
}

void Viewport::reveal(int index) {
    for (auto p = scene.objects[static_cast<std::size_t>(index)].parent;
         p >= 0; p = scene.objects[static_cast<std::size_t>(p)].parent)
        expanded[static_cast<std::size_t>(p)] = 1;
}

int Viewport::find_match(int start, int dir, bool include_start) {
    const int n = object_count();
    if (n <= 0 || query.empty())
        return start;
    int i = include_start ? start : start + dir;
    for (int k = 0; k < n; ++k) {
        if (i < 0)
            i = n - 1;
        if (i >= n)
            i = 0;
        if (name_matches(i)) {
            reveal(i);
            return i;
        }
        i += dir;
    }
    return start;
}

void Viewport::stop_search() {
    searching = false;
    formwright_sdl::stop_text_input();
}

void Viewport::close_outliner() {
    stop_search();
    outliner_open = false;
}

void Viewport::frame_cursor() {
    if (cursor < 0 || cursor >= object_count())
        return;
    if (models_dirty)
        rebuild_models();
    const auto i = static_cast<std::size_t>(cursor);
    if (i >= object_frames.size() || i >= object_model.size())
        return;
    // Where the object is now, moved, turned and scaled: the frame is its
    // geometry before the transform.
    const auto &frame = object_frames[i];
    const auto &m = object_model[i].m;
    target = mat4_point(object_model[i], frame.center);
    const float stretch =
        std::sqrt(std::max({m[0] * m[0] + m[1] * m[1] + m[2] * m[2],
                            m[4] * m[4] + m[5] * m[5] + m[6] * m[6],
                            m[8] * m[8] + m[9] * m[9] + m[10] * m[10]}));
    const float radius = std::max(frame.radius * stretch, kMinDistance);
    // Far enough that the whole object fits the view, with a margin.
    distance =
        std::clamp(radius / std::sin(std::max(view_half, 0.05F)) * 1.15F,
                   kMinDistance, kMaxDistance);
}

void Viewport::move_cursor(int delta) {
    rebuild_visible();
    const int n = static_cast<int>(visible.size());
    if (n <= 0)
        return;
    int vis = std::clamp(visible_index(cursor) + delta, 0, n - 1);
    // A mesh's contents are not stops on the way.
    const int way = delta < 0 ? -1 : 1;
    while (visible_kind[static_cast<std::size_t>(vis)] != 0 &&
           vis + way >= 0 && vis + way < n)
        vis += way;
    while (visible_kind[static_cast<std::size_t>(vis)] != 0 && vis > 0)
        --vis;
    cursor = visible[static_cast<std::size_t>(vis)];
    outliner_cursor_row = vis;
    clamp_outliner();
}

void Viewport::jump_visible(int vis) {
    rebuild_visible();
    const int n = static_cast<int>(visible.size());
    if (n <= 0)
        return;
    vis = std::clamp(vis, 0, n - 1);
    cursor = visible[static_cast<std::size_t>(vis)];
    outliner_cursor_row = -1;
    clamp_outliner();
}

void Viewport::begin_transform(Xf op) {
    if (cursor < 0 || cursor >= object_count())
        return;
    if (models_dirty)
        rebuild_models();
    // Collections expand to their contents; moving parents carry their
    // children so no object receives the gesture twice.
    auto picked = selected_objects;
    picked.insert(cursor);
    const auto targets =
        dcc::outliner_transform_targets(scene, picked, object_deleted);
    xf_targets.clear();
    dcc::Vec3 sum{};
    for (const int i : targets) {
        const auto index = static_cast<std::size_t>(i);
        XfTarget moving;
        moving.index = i;
        moving.start = object_xform[index];
        moving.center =
            mat4_point(object_model[index], object_frames[index].center);
        moving.frame = shown_frame(object_model[index]);
        const int parent = scene.objects[index].parent;
        if (parent >= 0 && parent < object_count() && parent != i)
            moving.to_parent =
                inverse_affine(object_model[static_cast<std::size_t>(parent)]);
        sum = add(sum, moving.center);
        xf_targets.push_back(moving);
    }
    if (xf_targets.empty())
        return;
    xf = op;
    xf_object = cursor;
    xf_start = object_xform[static_cast<std::size_t>(cursor)];
    xf_axis = -1;
    xf_plane = -1;
    xf_local = false;
    xf_numeric.clear();
    xf_angle = 0.F;
    formwright_sdl::mouse_state(&xf_anchor_x, &xf_anchor_y);
    // The pivot is the median point of everything moving; the local axes
    // drawn are the active object's.
    xf_pivot = scale(sum, 1.F / static_cast<float>(xf_targets.size()));
    xf_frame = shown_frame(object_model[static_cast<std::size_t>(cursor)]);
    int ax{}, ay{};
    scale_mouse(xf_anchor_x, xf_anchor_y, ax, ay);
    float px{}, py{};
    xf_pointer_angle = project_to_screen(xf_pivot, px, py)
                           ? std::atan2(static_cast<float>(ay) - py,
                                        static_cast<float>(ax) - px)
                           : 0.F;
}

bool Viewport::xf_moving(int index) const {
    return xf != Xf::none &&
           std::ranges::any_of(xf_targets, [index](const XfTarget &t) {
               return t.index == index;
           });
}

Mat4 Viewport::xf_rest_model(const XfTarget &moving) const {
    const auto index = static_cast<std::size_t>(moving.index);
    auto rest = local_matrix(moving.start, object_frames[index].center);
    const int parent = scene.objects[index].parent;
    if (parent >= 0 &&
        static_cast<std::size_t>(parent) < object_model.size() &&
        parent != moving.index)
        rest = mat4_multiply(object_model[static_cast<std::size_t>(parent)],
                             rest);
    return rest;
}

dcc::Vec3 Viewport::xf_current_pivot() {
    if (models_dirty)
        rebuild_models();
    dcc::Vec3 sum{};
    for (const auto &moving : xf_targets) {
        const auto index = static_cast<std::size_t>(moving.index);
        sum = add(
            sum, mat4_point(object_model[index], object_frames[index].center));
    }
    return xf_targets.empty()
               ? xf_pivot
               : scale(sum, 1.F / static_cast<float>(xf_targets.size()));
}

dcc::Vec3 Viewport::transform_axis() {
    if (xf_axis < 0)
        return normalize(scale(orbit_offset(), -1.F));
    if (xf_local)
        return xf_frame[static_cast<std::size_t>(xf_axis)];
    return shown_axis_direction(xf_axis);
}

dcc::Vec3 Viewport::shown_rotation(std::size_t index) {
    const auto stored = object_xform[index].rotation;
    const auto memo = shown_rotations.find(index);
    if (memo != shown_rotations.end() && memo->second.stored == stored)
        return memo->second.shown;
    // Near the last angles shown, or with none, near the stored ones read in
    // the shown frame, which is exact for a turn about a single axis.
    const auto anchor = memo != shown_rotations.end()
                            ? memo->second.shown
                            : shown_from_stored(stored);
    const auto shown = dcc::z_up_euler(stored, anchor);
    shown_rotations[index] = {stored, shown};
    return shown;
}

void Viewport::set_shown_rotation(std::size_t index, dcc::Vec3 shown) {
    auto &rotation = object_xform[index].rotation;
    rotation = dcc::y_up_euler(shown, rotation);
    shown_rotations[index] = {rotation, shown};
}

void Viewport::cancel_transform() {
    xf_by_handle = false;
    if (xf == Xf::none)
        return;
    for (const auto &moving : xf_targets)
        object_xform[static_cast<std::size_t>(moving.index)] = moving.start;
    xf = Xf::none;
    xf_object = -1;
    xf_numeric.clear();
    models_dirty = true;
}

void Viewport::confirm_transform() {
    xf_by_handle = false;
    // Only the confirmed result is journalled, all of it in one record so one
    // undo takes it back. Committing each mouse-move state would append
    // thousands of records for one pull.
    if (xf != Xf::none && !xf_targets.empty()) {
        dcc::Transaction change;
        bool fixtures = false;
        for (const auto &moving : xf_targets) {
            const auto index = static_cast<std::size_t>(moving.index);
            const auto id = bridge.id_at(index);
            if (!id || object_xform[index] == moving.start)
                continue;
            change.commands.emplace_back(
                dcc::SetObjectTransform{id, object_xform[index]});
            const auto kind = scene.objects[index].type;
            fixtures = fixtures || kind == dcc::PreviewObjectType::light ||
                       kind == dcc::PreviewObjectType::camera;
        }
        if (!change.commands.empty()) {
            if (!bridge.commit(change)) {
                // A rejected transform (a zero scale, say) must not linger on
                // screen.
                for (const auto &moving : xf_targets)
                    object_xform[static_cast<std::size_t>(moving.index)] =
                        moving.start;
                models_dirty = true;
                journal_note = "Transform rejected: " + bridge.last_error();
                journal_note_until = formwright_sdl::ticks() + 3200;
            } else {
                note_scene_edit();
                // Republishes the snapshot the renderer caches against;
                // without it the confirmed pose drew as the pre-move one
                // until something else republished. A transform leaves every
                // vertex alone, so the costly geometry hash is reused.
                xf = Xf::none;
                sync_from_scene(true);
                if (fixtures)
                    refresh_fixtures();
            }
        }
    }
    xf = Xf::none;
    xf_object = -1;
    xf_targets.clear();
    xf_numeric.clear();
}

// Maps the pointer offset since the gesture began onto the active operation.
float Viewport::nice_step(float least) {
    if (!(least > 0.F) || !std::isfinite(least))
        return 0.F;
    const float base = std::pow(10.F, std::floor(std::log10(least)));
    for (const float m : {1.F, 2.F, 5.F})
        if (base * m >= least)
            return base * m;
    return base * 10.F;
}

float Viewport::snap_step_units(dcc::Vec3 at) {
    const float metres = metres_per_unit();
    if (snap_step_m > 0.F)
        return snap_step_m / metres;
    const float per_pixel = world_per_pixel_at(at);
    const float step = nice_step(kSnapPx * per_pixel * metres) / metres;
    return step > 0.F ? step : 1e-3F;
}

std::optional<dcc::Vec3> Viewport::surface_at(int px, int py) {
    dcc::Vec3 origin{}, direction{};
    pointer_ray(px, py, origin, direction);
    if (models_dirty)
        rebuild_models();
    const auto count = scene.objects.size();
    std::vector<std::array<float, 16>> models(count);
    std::vector<std::uint8_t> skip(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        if (i >= object_model.size() || i >= object_frames.size()) {
            skip[i] = 1;
            continue;
        }
        models[i] = object_model[i].m;
        // Only objects whose bounding sphere the ray meets are walked.
        const auto &frame = object_frames[i];
        const auto &m = object_model[i].m;
        const float reach =
            frame.radius *
            std::sqrt(std::max({m[0] * m[0] + m[1] * m[1] + m[2] * m[2],
                                m[4] * m[4] + m[5] * m[5] + m[6] * m[6],
                                m[8] * m[8] + m[9] * m[9] + m[10] * m[10]}));
        const auto off = cross(
            sub(mat4_point(object_model[i], frame.center), origin), direction);
        skip[i] =
            !frame.has_bounds || dot(off, off) > reach * reach * 1.0001F ||
            dcc::preview_object_hidden(scene.objects, static_cast<int>(i),
                                       false, object_deleted);
    }
    const auto hit =
        dcc::outliner_ray_hit(scene, models, origin, direction, skip);
    if (!hit)
        return std::nullopt;
    return hit->point;
}

void Viewport::zoom_toward(float factor, int px, int py) {
    const float next =
        std::clamp(distance * factor, kMinDistance, kMaxDistance);
    const float applied = next / distance;
    // Scaling the whole view about the point under the pointer keeps that
    // point where it is on screen, and lets the camera close on the surface
    // instead of on the orbit centre, which may be deep inside the object.
    if (applied != 1.F) {
        // While sculpting, the clay on screen is the session's, not the
        // object's mesh, which is the shape from before the session (and,
        // hidden or reshaped, often not under the pointer at all). Missing
        // it zoomed toward the orbit centre, which after a pan or orbit is
        // off to one side of or behind the surface, so the view stalled
        // short of the clay being looked at.
        std::optional<dcc::Vec3> hit;
        if (sculpt_on) {
            dcc::Vec3 origin{}, direction{};
            pointer_ray(px, py, origin, direction);
            if (surface_mode && surface) {
                if (const auto on = surface->stroke_point(origin, direction))
                    hit = on->point;
            } else if (sculpt) {
                hit = sculpt->hit(origin, direction);
            }
        }
        if (!hit)
            hit = surface_at(px, py);
        if (hit)
            target = add(*hit, scale(sub(target, *hit), applied));
    }
    distance = next;
}

bool Viewport::land_on_surface(int mx, int my) {
    int sx{}, sy{};
    scale_mouse(mx, my, sx, sy);
    dcc::Vec3 origin{}, direction{};
    pointer_ray(sx, sy, origin, direction);
    if (models_dirty)
        rebuild_models();
    // What moves, and what a moving parent carries, is looked through; so is
    // anything whose bounding sphere the ray passes by, which spares the
    // triangle walk on all but the objects near the pointer.
    const auto carried = [this](int index) {
        for (int walk = index, guard = 0; walk >= 0 && guard < object_count();
             walk = scene.objects[static_cast<std::size_t>(walk)].parent,
                 ++guard)
            if (xf_moving(walk))
                return true;
        return false;
    };
    const auto count = scene.objects.size();
    std::vector<std::array<float, 16>> models(count);
    std::vector<std::uint8_t> skip(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        if (i >= object_model.size() || i >= object_frames.size()) {
            skip[i] = 1;
            continue;
        }
        models[i] = object_model[i].m;
        const auto &frame = object_frames[i];
        const auto &m = object_model[i].m;
        const float reach =
            frame.radius *
            std::sqrt(std::max({m[0] * m[0] + m[1] * m[1] + m[2] * m[2],
                                m[4] * m[4] + m[5] * m[5] + m[6] * m[6],
                                m[8] * m[8] + m[9] * m[9] + m[10] * m[10]}));
        const auto to_center =
            sub(mat4_point(object_model[i], frame.center), origin);
        const auto off = cross(to_center, direction);
        const bool passes_by =
            !frame.has_bounds || dot(off, off) > reach * reach * 1.0001F;
        skip[i] =
            passes_by || carried(static_cast<int>(i)) ||
            dcc::preview_object_hidden(scene.objects, static_cast<int>(i),
                                       false, object_deleted);
    }
    const auto hit =
        dcc::outliner_ray_hit(scene, models, origin, direction, skip);
    if (!hit)
        return false;
    const auto active_it =
        std::ranges::find_if(xf_targets, [this](const XfTarget &t) {
            return t.index == xf_object;
        });
    const auto &active =
        active_it != xf_targets.end() ? *active_it : xf_targets.front();
    const auto rest = xf_rest_model(active);
    const auto &frame = object_frames[static_cast<std::size_t>(active.index)];
    const auto base =
        mat4_point(rest, {frame.center.x, frame.lo.y, frame.center.z});
    // The turn that stands the active object's up axis on the normal.
    dcc::Vec3 axis{0.F, 1.F, 0.F};
    float angle = 0.F;
    if (snap_align_normal) {
        const auto up_axis = normalize(mat4_vector(rest, {0.F, 1.F, 0.F}));
        const auto turn = cross(up_axis, hit->normal);
        const float sine = std::sqrt(dot(turn, turn));
        const float cosine = dot(up_axis, hit->normal);
        if (sine > 1e-5F) {
            axis = scale(turn, 1.F / sine);
            angle = std::atan2(sine, cosine);
        } else if (cosine < 0.F) {
            axis = normalize(mat4_vector(rest, {1.F, 0.F, 0.F}));
            angle = 3.14159265F;
        }
    }
    const auto r = dcc::axis_rotation(axis, angle);
    const auto rotate = [&r](dcc::Vec3 v) {
        return dcc::Vec3{r[0] * v.x + r[1] * v.y + r[2] * v.z,
                         r[3] * v.x + r[4] * v.y + r[5] * v.z,
                         r[6] * v.x + r[7] * v.y + r[8] * v.z};
    };
    // The pivot goes where it puts the base on the hit point; every centre
    // keeps its place about it, turned with the rest.
    const auto pivot = sub(hit->point, rotate(sub(base, xf_pivot)));
    for (const auto &moving : xf_targets) {
        auto &transform = object_xform[static_cast<std::size_t>(moving.index)];
        transform.scale = moving.start.scale;
        transform.rotation = moving.start.rotation;
        if (angle != 0.F) {
            auto local = mat4_vector(moving.to_parent, axis);
            local = dot(local, local) > 1e-20F ? normalize(local) : axis;
            transform.rotation =
                dcc::turn_euler(moving.start.rotation, local, angle);
        }
        const auto centre = add(pivot, rotate(sub(moving.center, xf_pivot)));
        transform.translation =
            add(moving.start.translation,
                mat4_vector(moving.to_parent, sub(centre, moving.center)));
    }
    return true;
}

bool Viewport::xf_handles_visible() {
    return show_xf_handles && xf == Xf::none && !sculpt_on &&
           !paint.painting() && !edit_mode && !mesh_edit && !retopo.on &&
           cursor >= 0 && cursor < object_count() &&
           selected_objects.contains(cursor) &&
           static_cast<std::size_t>(cursor) < object_frames.size() &&
           object_frames[static_cast<std::size_t>(cursor)].has_bounds;
}

std::optional<Viewport::XfHandleLayout> Viewport::xf_handle_layout() {
    if (!xf_handles_visible())
        return std::nullopt;
    if (models_dirty)
        rebuild_models();
    const auto index = static_cast<std::size_t>(cursor);
    if (index >= object_model.size())
        return std::nullopt;
    const auto &model = object_model[index];
    XfHandleLayout layout;
    layout.pivot = mat4_point(model, object_frames[index].center);
    const float pixel = world_per_pixel_at(layout.pivot);
    if (!(pixel > 0.F) || !std::isfinite(pixel))
        return std::nullopt;
    layout.arm = kXfHandleArmPx * pixel;
    layout.move_axes = {shown_axis_direction(0), shown_axis_direction(1),
                        shown_axis_direction(2)};
    layout.scale_axes = shown_frame(model);
    for (auto &axis : layout.scale_axes)
        axis = dot(axis, axis) > 1e-20F ? normalize(axis) : axis;
    return layout;
}

Viewport::XfHandleShapes
Viewport::xf_handle_shapes(const XfHandleLayout &layout) {
    XfHandleShapes shapes;
    const auto &p = layout.pivot;
    const float arm = layout.arm;
    const auto to_eye = sub(add(target, orbit_offset()), p);
    // An axis turned toward the camera, so the arcs and squares between two
    // axes sit in the quadrant that faces it.
    const auto facing = [&](dcc::Vec3 axis) {
        return dot(axis, to_eye) >= 0.F ? axis : scale(axis, -1.F);
    };
    constexpr int kArcSteps = 24;
    for (std::size_t a = 0; a < 3; ++a) {
        const auto d = layout.move_axes[a];
        shapes.shaft[a] = add(p, scale(d, arm * 0.16F));
        shapes.cone_base[a] = add(p, scale(d, arm * 0.7F));
        shapes.tip[a] = add(p, scale(d, arm * 0.92F));
        shapes.cube[a] = add(p, scale(layout.scale_axes[a], arm * 1.12F));
        // Rotate about move axis a: a quarter arc between the other two,
        // short of both so it clears their arrows.
        const auto u = facing(layout.move_axes[(a + 1) % 3]);
        const auto v = facing(layout.move_axes[(a + 2) % 3]);
        auto &arc = shapes.arcs[a];
        for (int i = 0; i <= kArcSteps; ++i) {
            const float t =
                0.2F + 1.1708F * static_cast<float>(i) / kArcSteps; // radians
            arc.push_back(add(p, add(scale(u, std::cos(t) * arm * 0.8F),
                                     scale(v, std::sin(t) * arm * 0.8F))));
        }
        // Planar scale leaving scale axis a: a square between the other two.
        const auto su = facing(layout.scale_axes[(a + 1) % 3]);
        const auto sv = facing(layout.scale_axes[(a + 2) % 3]);
        const auto centre = add(p, scale(add(su, sv), arm * 0.32F));
        const float h = arm * 0.08F;
        shapes.planes[a] = {add(centre, add(scale(su, -h), scale(sv, -h))),
                            add(centre, add(scale(su, h), scale(sv, -h))),
                            add(centre, add(scale(su, h), scale(sv, h))),
                            add(centre, add(scale(su, -h), scale(sv, h)))};
    }
    const float pixel = arm / kXfHandleArmPx;
    shapes.cone_radius = 6.F * pixel;
    shapes.cube_half = 5.F * pixel;
    shapes.centre_half = 6.5F * pixel;
    shapes.ring_px = 17.F;
    return shapes;
}

// The handle under a drawable-pixel point, the small and precise ones
// first: the centre cube, an axis cube, an arrow, a planar square, the
// free-move ring, then an arc.
Viewport::XfHandle Viewport::xf_handle_at(float px, float py) {
    const auto layout = xf_handle_layout();
    return layout ? handle_at(*layout, px, py) : XfHandle{};
}

Viewport::XfHandle Viewport::handle_at(const XfHandleLayout &handles, float px,
                                       float py) {
    const auto *layout = &handles;
    float cx{}, cy{};
    if (!project_to_screen(layout->pivot, cx, cy))
        return {};
    const auto shapes = xf_handle_shapes(*layout);
    const auto near_point = [&](dcc::Vec3 p, float reach) {
        float x{}, y{};
        return project_to_screen(p, x, y) &&
               std::hypot(px - x, py - y) < reach;
    };
    const auto near_segment = [&](dcc::Vec3 a, dcc::Vec3 b, float reach) {
        float ax{}, ay{}, bx{}, by{};
        if (!project_to_screen(a, ax, ay) || !project_to_screen(b, bx, by))
            return false;
        const float dx = bx - ax, dy = by - ay;
        const float length2 = dx * dx + dy * dy;
        const float t =
            length2 > 1e-6F
                ? std::clamp(((px - ax) * dx + (py - ay) * dy) / length2, 0.F,
                             1.F)
                : 0.F;
        return std::hypot(px - (ax + t * dx), py - (ay + t * dy)) < reach;
    };
    // Inside a projected convex quad, whichever way it winds.
    const auto inside = [&](const std::array<dcc::Vec3, 4> &quad) {
        std::array<float, 8> s{};
        for (std::size_t i = 0; i < 4; ++i)
            if (!project_to_screen(quad[i], s[i * 2], s[i * 2 + 1]))
                return false;
        int sign = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            const std::size_t j = (i + 1) % 4;
            const float c = (s[j * 2] - s[i * 2]) * (py - s[i * 2 + 1]) -
                            (s[j * 2 + 1] - s[i * 2 + 1]) * (px - s[i * 2]);
            const int here = c > 0.F ? 1 : (c < 0.F ? -1 : 0);
            if (here != 0 && sign != 0 && here != sign)
                return false;
            if (here != 0)
                sign = here;
        }
        return true;
    };
    if (std::hypot(px - cx, py - cy) < 10.F)
        return {Xf::scale, -1};
    for (int a = 0; a < 3; ++a)
        if (near_point(shapes.cube[static_cast<std::size_t>(a)], 10.F))
            return {Xf::scale, a};
    for (int a = 0; a < 3; ++a) {
        const auto i = static_cast<std::size_t>(a);
        if (near_segment(shapes.cone_base[i], shapes.tip[i], 9.F) ||
            near_segment(shapes.shaft[i], shapes.cone_base[i], 6.F))
            return {Xf::grab, a};
    }
    for (int a = 0; a < 3; ++a)
        if (inside(shapes.planes[static_cast<std::size_t>(a)]))
            return {Xf::scale, -1, a};
    if (std::abs(std::hypot(px - cx, py - cy) - shapes.ring_px) < 5.F)
        return {Xf::grab, -1};
    for (int a = 0; a < 3; ++a) {
        const auto &arc = shapes.arcs[static_cast<std::size_t>(a)];
        for (std::size_t i = 0; i + 1 < arc.size(); ++i)
            if (near_segment(arc[i], arc[i + 1], 7.F))
                return {Xf::rotate, a};
    }
    return {};
}

void Viewport::press_xf_handle(int mx, int my, int raw_x, int raw_y) {
    const auto handle =
        xf_handle_at(static_cast<float>(mx), static_cast<float>(my));
    if (handle.op == Xf::none)
        return;
    const auto layout = xf_handle_layout();
    begin_transform(handle.op);
    if (xf == Xf::none)
        return;
    xf_axis = handle.axis;
    xf_plane = handle.plane;
    xf_local = false;
    xf_by_handle = true;
    // Anchored at the press itself, not wherever the system cursor is.
    xf_anchor_x = raw_x;
    xf_anchor_y = raw_y;
    float px{}, py{};
    xf_pointer_angle = project_to_screen(xf_pivot, px, py)
                           ? std::atan2(static_cast<float>(my) - py,
                                        static_cast<float>(mx) - px)
                           : 0.F;
    float cx{}, cy{};
    xf_handle_press_px = layout && project_to_screen(layout->pivot, cx, cy)
                             ? std::hypot(static_cast<float>(mx) - cx,
                                          static_cast<float>(my) - cy)
                             : 0.F;
}

bool Viewport::xf_snapping() const {
    return snap_increments != ((SDL_GetModState() & KMOD_CTRL) != 0);
}

void Viewport::update_transform(int mx, int my) {
    if (xf == Xf::none || xf_targets.empty())
        return;
    const float dx = static_cast<float>(mx - xf_anchor_x);
    const float dy = static_cast<float>(my - xf_anchor_y);
    const float typed =
        xf_numeric.empty() ? 0.F : std::strtof(xf_numeric.c_str(), nullptr);
    const bool has_typed = !xf_numeric.empty();
    dcc::Vec3 right{}, up{};
    camera_basis(right, up);
    // The axis a moving works along: its own when local, else the gesture's.
    const auto axis_of = [&](const XfTarget &moving) {
        return xf_local && xf_axis >= 0
                   ? moving.frame[static_cast<std::size_t>(xf_axis)]
                   : transform_axis();
    };
    // Moves a moving's centre by `world`: the translation is in its parent's
    // space, and the centre is the pivot every turn and scale keeps fixed.
    const auto shift = [](const XfTarget &moving, dcc::Vec3 world) {
        return add(moving.start.translation,
                   mat4_vector(moving.to_parent, world));
    };
    if (xf == Xf::grab && snap_surface && !has_typed && xf_axis < 0 &&
        land_on_surface(mx, my)) {
        models_dirty = true;
        return;
    }
    if (xf == Xf::grab) {
        // Screen-space pull scaled by orbit distance keeps the object under
        // the pointer at any zoom level.
        const float unit = distance * 0.0025F;
        const dcc::Vec3 pull =
            add(scale(right, dx * unit), scale(up, -dy * unit));
        // Snapping takes the move in whole grid steps: along the axis when
        // there is one, else on each world axis.
        const bool snapping = xf_snapping();
        const float step = snap_step_units(xf_pivot);
        const auto snap = [&](float v) {
            return snapping ? std::round(v / step) * step : v;
        };
        for (const auto &moving : xf_targets) {
            dcc::Vec3 delta = {snap(pull.x), snap(pull.y), snap(pull.z)};
            if (xf_axis >= 0) {
                // Along the world's axis, or the object's own one. Typed
                // values are in metres, as the readout shows them.
                const auto axis = axis_of(moving);
                delta = scale(axis, has_typed ? typed / metres_per_unit()
                                              : snap(dot(pull, axis)));
            }
            auto &transform =
                object_xform[static_cast<std::size_t>(moving.index)];
            // Off a surface again: whatever a landing turned comes back.
            transform.rotation = moving.start.rotation;
            transform.translation = shift(moving, delta);
        }
    } else if (xf == Xf::rotate) {
        // The pointer circles the pivot on screen, as in Blender: the angle
        // it sweeps there is the turn, however far out it is.
        int sx{}, sy{};
        scale_mouse(mx, my, sx, sy);
        float px{}, py{};
        if (project_to_screen(xf_pivot, px, py) &&
            std::hypot(static_cast<float>(sx) - px,
                       static_cast<float>(sy) - py) > 4.F) {
            const float now = std::atan2(static_cast<float>(sy) - py,
                                         static_cast<float>(sx) - px);
            float step = now - xf_pointer_angle;
            step -= 6.2831853F * std::round(step / 6.2831853F);
            xf_pointer_angle = now;
            // Clockwise on screen (y runs down) is a right-handed turn about
            // the axis into the screen; an axis facing the viewer turns the
            // other way.
            const auto into = normalize(scale(orbit_offset(), -1.F));
            xf_angle += dot(transform_axis(), into) < 0.F ? -step : step;
        }
        xf_turn_axis = transform_axis();
        constexpr float kTurn = 15.F * 0.017453292F;
        const float radians = has_typed ? typed * 0.017453292F
                              : xf_snapping()
                                  ? std::round(xf_angle / kTurn) * kTurn
                                  : xf_angle;
        for (const auto &moving : xf_targets) {
            const auto world_axis = normalize(axis_of(moving));
            // The object turns about the axis carried into its parent's
            // space, where its rotation is.
            auto axis = mat4_vector(moving.to_parent, world_axis);
            axis = dot(axis, axis) > 1e-20F ? normalize(axis) : world_axis;
            auto &transform =
                object_xform[static_cast<std::size_t>(moving.index)];
            transform.rotation =
                dcc::turn_euler(moving.start.rotation, axis, radians);
            // And its centre swings round the median point.
            const auto turn = dcc::axis_rotation(world_axis, radians);
            const auto offset = sub(moving.center, xf_pivot);
            const dcc::Vec3 swung{
                turn[0] * offset.x + turn[1] * offset.y + turn[2] * offset.z,
                turn[3] * offset.x + turn[4] * offset.y + turn[5] * offset.z,
                turn[6] * offset.x + turn[7] * offset.y + turn[8] * offset.z};
            transform.translation = shift(moving, sub(swung, offset));
        }
    } else if (xf == Xf::scale) {
        float factor =
            has_typed ? typed : std::max(0.01F, 1.F + (dx - dy) * 0.005F);
        // An axis cube, pressed far out: as far from the pivot as the
        // pointer now is, against where it was pressed. The centre and
        // plane handles sit too near the pivot for that ratio -- a pixel
        // out from the centre's 10 px doubled the size and shrinking below
        // 1 was out of reach -- so they drag as the S key does.
        if (!has_typed && xf_by_handle && xf_axis >= 0 &&
            xf_handle_press_px > 1.F) {
            int sx{}, sy{};
            scale_mouse(mx, my, sx, sy);
            float cx{}, cy{};
            if (project_to_screen(xf_pivot, cx, cy))
                factor =
                    std::max(0.01F, std::hypot(static_cast<float>(sx) - cx,
                                               static_cast<float>(sy) - cy) /
                                        xf_handle_press_px);
        }
        if (!has_typed && xf_snapping())
            factor = std::max(0.1F, std::round(factor * 10.F) / 10.F);
        for (const auto &moving : xf_targets) {
            auto &transform =
                object_xform[static_cast<std::size_t>(moving.index)];
            transform.scale = moving.start.scale;
            const auto offset = sub(moving.center, xf_pivot);
            dcc::Vec3 moved = scale(offset, factor);
            if (xf_axis < 0 && xf_plane < 0) {
                transform.scale = scale(moving.start.scale, factor);
            } else {
                // One axis, or the two a planar handle leaves: each is a
                // stored one of the object's own, sign aside.
                moved = offset;
                for (int shown = 0; shown < 3; ++shown) {
                    if (xf_axis >= 0 ? shown != xf_axis : shown == xf_plane)
                        continue;
                    const int axis = stored_axis(shown);
                    if (axis == 0)
                        transform.scale.x *= factor;
                    else if (axis == 1)
                        transform.scale.y *= factor;
                    else
                        transform.scale.z *= factor;
                    // Spacing stretches along that axis only.
                    const auto along =
                        moving.frame[static_cast<std::size_t>(shown)];
                    moved = add(moved, scale(along, (factor - 1.F) *
                                                        dot(offset, along)));
                }
            }
            transform.translation = shift(moving, sub(moved, offset));
        }
    }
    models_dirty = true;
}

void Viewport::set_expanded_all(char value) {
    for (std::size_t i = 0; i < expanded.size(); ++i)
        if (!outliner_children[i].empty())
            expanded[i] = value;
    if (value == 0) {
        // Keep the cursor addressable: walk it up to the outermost collapsed
        // root.
        for (auto p = scene.objects[static_cast<std::size_t>(cursor)].parent;
             p >= 0; p = scene.objects[static_cast<std::size_t>(p)].parent)
            cursor = p;
    }
}

// --- primitives: add, regenerate, delete ---------------------------------
// Everything an appended preview object needs before it can be selected,
// drawn, or deleted. The transactional identity is the part that used to be
// missing: a viewport-side add wrote straight into the display scene, so it
// had no ObjectId, could not be undone, never reached the journal, and could
// never be deleted -- delete needs exactly that ID.
int Viewport::register_new_object(const std::string &name,
                                  const dcc::Transform *initial, bool quiet,
                                  bool keep_parent) {
    const auto index = static_cast<int>(scene.objects.size()) - 1;
    object_xform.resize(scene.objects.size());
    object_model.resize(scene.objects.size());
    object_deleted.resize(scene.objects.size(), 0);
    expanded.push_back(1);
    if (initial)
        object_xform[static_cast<std::size_t>(index)] = *initial;
    auto &parent = scene.objects[static_cast<std::size_t>(index)].parent;
    // Into the active collection, unless it carries a transform that would
    // move what is added.
    if (!keep_parent && parent < 0) {
        const int active = active_collection_index();
        if (active >= 0 && active < index &&
            object_model[static_cast<std::size_t>(active)].m == Mat4{}.m)
            parent = active;
    }
    static_cast<void>(dcc::preview_reparent(scene, index, parent));
    rebuild_outliner_tree();
    if (!bridge.create_object(static_cast<std::size_t>(index), name,
                              object_xform[static_cast<std::size_t>(index)]))
        say("Added, but not journalled: " + bridge.last_error());
    else {
        note_scene_edit();
        if (!quiet)
            sync_from_scene();
    }
    cursor = index;
    selected_objects.clear();
    selected_objects.insert(index);
    models_dirty = true;
    return index;
}

// Write a primitive's geometry and point `object` at it.
bool Viewport::write_primitive_geometry(int object, dcc::PrimitiveKind kind,
                                        const dcc::PrimitiveParams &params,
                                        bool rewind) {
    const auto mesh = dcc::build_primitive(kind, params);
    if (mesh.indices.empty())
        return false;
    dcc::PreviewScene part;
    part.vertices = mesh.vertices;
    part.indices = mesh.indices;
    part.draws.push_back(
        dcc::PreviewDraw{0,
                         static_cast<std::uint32_t>(mesh.indices.size()),
                         {0.9F, 0.9F, 0.9F},
                         dcc::kStartingRoughness,
                         0.F,
                         {-1, -1, -1, -1, -1, -1}});
    return write_object_geometry(object, part, adjust_mark, adjust_mark_valid,
                                 rewind);
}

// Point `object` at fresh geometry: the vertices, indices and draws of
// `part`, whose draw ranges index its own arrays. The shared arrays are
// append-only because every other draw holds baked offsets into them, so a
// regeneration (the adjust and grow panels) appends a fresh range and
// repoints the object rather than editing in place -- the same trade the
// sculpt commit makes, and for the same reason.
bool Viewport::write_object_geometry(int object, const dcc::PreviewScene &part,
                                     GeometryMark &mark, bool &mark_valid,
                                     bool rewind) {
    if (part.indices.empty() || part.draws.empty() || object < 0 ||
        object >= static_cast<int>(scene.objects.size()))
        return false;
    // Rewind to where this object's geometry last started, when it is still
    // the tail of the arrays. Appending instead -- which is what this did
    // first -- both retained every superseded copy and left its draws behind
    // with no owner, and an unowned draw still rendered: that is what stacked
    // a sphere inside every earlier sphere as the radius was adjusted. When
    // the range is no longer the tail (something else appended after it) the
    // append path is still correct, and the stranded draws are now skipped
    // rather than drawn.
    if (rewind && mark_valid &&
        mark.draws + mark.count == scene.draws.size() &&
        mark.indices <= scene.indices.size() &&
        mark.vertices <= scene.vertices.size()) {
        scene.draws.resize(mark.draws);
        scene.indices.resize(mark.indices);
        scene.vertices.resize(mark.vertices);
        if (scene.vertex_materials.size() > mark.vertices)
            scene.vertex_materials.resize(mark.vertices);
    }
    mark = {scene.vertices.size(), scene.indices.size(), scene.draws.size(),
            part.draws.size()};
    mark_valid = true;
    const auto voff = static_cast<std::uint32_t>(scene.vertices.size());
    const auto ioff = static_cast<std::uint32_t>(scene.indices.size());
    // The part's voxel paint, when it has some, lines up with its vertices.
    if (dcc::has_vertex_materials(part)) {
        scene.vertex_materials.resize(voff, dcc::PreviewVertexMaterial{});
        scene.vertex_materials.insert(scene.vertex_materials.end(),
                                      part.vertex_materials.begin(),
                                      part.vertex_materials.end());
    }
    scene.vertices.insert(scene.vertices.end(), part.vertices.begin(),
                          part.vertices.end());
    dcc::fit_vertex_materials(scene);
    for (const auto index : part.indices)
        scene.indices.push_back(index + voff);
    for (auto draw : part.draws) {
        draw.first_index += ioff;
        scene.draws.push_back(draw);
    }
    auto &node = scene.objects[static_cast<std::size_t>(object)];
    node.first_draw = static_cast<std::uint32_t>(mark.draws);
    node.draw_count = static_cast<std::uint32_t>(part.draws.size());
    draw_owner.assign(scene.draws.size(), -1);
    for (std::size_t oi = 0; oi < scene.objects.size(); ++oi)
        for (std::uint32_t d = 0; d < scene.objects[oi].draw_count; ++d) {
            const auto di =
                static_cast<std::size_t>(scene.objects[oi].first_draw) + d;
            if (di < draw_owner.size())
                draw_owner[di] = static_cast<int>(oi);
        }
    // Only the new tail goes to the GPU. Everything before the mark is
    // unchanged, and re-sending the whole scene -- hundreds of megabytes on
    // a sculpted file -- is what made each nudge of the adjust panel take a
    // second. The buffers are only reallocated when the tail outgrows them,
    // with headroom so a growing primitive does not reallocate every step.
    upload_tail(GL_ARRAY_BUFFER, vbo, scene.vertices, mark.vertices);
    upload_tail(GL_ELEMENT_ARRAY_BUFFER, ebo, scene.indices, mark.indices);
    update_object_frame(object);
    rebuild_channels();
    ++transform_revision;
    // Nothing else is waiting to be hashed, so this edit's change can be
    // marked without the frame re-hashing every vertex in the scene: the
    // hash only has to differ, and textures are untouched.
    const bool hash_current = hashed_geometry_revision == geometry_revision;
    ++geometry_revision;
    if (hash_current) {
        preview_dependency_hash =
            (preview_dependency_hash ^ geometry_revision) * 0x100000001B3ULL;
        hashed_geometry_revision = geometry_revision;
    }
    models_dirty = true;
    return true;
}

// Send `data` from `first` on to `buffer`, keeping what is before it. The
// buffer is reallocated, and all of `data` sent, only when it is too small.
template <class T>
void Viewport::upload_tail(GLenum buffer_target, GLuint buffer,
                           const std::vector<T> &data, std::size_t first) {
    glBindBuffer(buffer_target, buffer);
    GLint64 have{};
    glGetBufferParameteri64v(buffer_target, GL_BUFFER_SIZE, &have);
    const auto need = static_cast<GLint64>(data.size() * sizeof(T));
    if (need > have) {
        const auto room = need + std::max<GLint64>(need / 16, 1 << 20);
        glBufferData(buffer_target, static_cast<GLsizeiptr>(room), nullptr,
                     GL_STATIC_DRAW);
        first = 0;
    }
    if (first < data.size())
        glBufferSubData(
            buffer_target, static_cast<GLintptr>(first * sizeof(T)),
            static_cast<GLsizeiptr>((data.size() - first) * sizeof(T)),
            data.data() + first);
}

// Recompute one object's frame. Only an object with no parent and no
// children can be done alone: a parent's bounds are its children's union,
// so anything in a hierarchy falls back to the whole scene.
void Viewport::update_object_frame(int object) {
    const auto n = scene.objects.size();
    const auto &node = scene.objects[static_cast<std::size_t>(object)];
    bool alone = node.parent < 0 && object_frames.size() + 1 >= n;
    for (std::size_t i = 0; alone && i < n; ++i)
        alone = scene.objects[i].parent != object;
    if (!alone) {
        object_frames = compute_object_frames(scene);
        return;
    }
    object_frames.resize(n);
    dcc::Vec3 low{1e30F, 1e30F, 1e30F}, high{-1e30F, -1e30F, -1e30F};
    bool any = false;
    for (std::uint32_t d = 0; d < node.draw_count; ++d) {
        const auto &draw = scene.draws[node.first_draw + d];
        for (std::uint32_t i = 0; i < draw.index_count; ++i) {
            const auto &p =
                scene.vertices[scene.indices[draw.first_index + i]].position;
            low = {std::min(low.x, p.x), std::min(low.y, p.y),
                   std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y),
                    std::max(high.z, p.z)};
            any = true;
        }
    }
    ObjectFrame frame{};
    if (any) {
        frame.center = scale(add(low, high), 0.5F);
        const auto extent = sub(high, low);
        frame.radius = std::max(0.05F, std::sqrt(dot(extent, extent)) * 0.5F);
        frame.lo = low;
        frame.hi = high;
        frame.has_bounds = true;
    }
    object_frames[static_cast<std::size_t>(object)] = frame;
}

int Viewport::add_primitive(dcc::PrimitiveKind kind) {
    const std::string name = dcc::primitive_name(kind);
    // Parent -1, i.e. the scene root. The old add hard-coded parent 0, which
    // quietly made every added object a child of whatever happened to be first
    // in the outliner.
    scene.objects.push_back({name, 0, 0, -1, dcc::PreviewNodeKind::object,
                             dcc::PreviewObjectType::mesh, false, false});
    const int index = static_cast<int>(scene.objects.size()) - 1;
    if (!write_primitive_geometry(index, kind,
                                  dcc::primitive_defaults(kind))) {
        scene.objects.pop_back();
        say("Could not build a " + name);
        return -1;
    }
    static_cast<void>(register_new_object(name));
    adjust_object = index;
    adjust_kind = kind;
    adjust_params = dcc::primitive_defaults(kind);
    adjust_field = 0;
    return index;
}

// The selection, and only with `hierarchy` what it holds: otherwise what it
// holds stays and moves up, so nothing is left with no parent row to sit
// under.
std::vector<int> Viewport::delete_targets(bool hierarchy) {
    std::vector<int> targets;
    const auto count = static_cast<int>(scene.objects.size());
    for (int i = 0; i < count; ++i) {
        if (object_deleted[static_cast<std::size_t>(i)] != 0)
            continue;
        for (int walk = i, guard = 0;
             walk >= 0 && walk < count && guard < 4096;
             walk = scene.objects[static_cast<std::size_t>(walk)].parent,
                 ++guard) {
            if (!selected_objects.contains(walk))
                continue;
            if (walk == i || hierarchy) {
                targets.push_back(i);
                break;
            }
        }
    }
    return targets;
}

void Viewport::ask_delete(bool hierarchy) {
    const auto targets = delete_targets(hierarchy);
    if (targets.empty()) {
        say("Nothing selected to delete");
        return;
    }
    const auto named =
        scene.objects[static_cast<std::size_t>(targets.front())].name;
    console_note = targets.size() == 1
                       ? "Delete " + named + "?"
                       : "Delete " + named + " and " +
                             std::to_string(targets.size() - 1) + " more?";
    delete_hierarchy_pending = hierarchy;
    adjust_open = false;
    console_open = true;
    console_kind = 4;
    console_page = 0;
    console_sel = 0;
}

void Viewport::add_collection_action() {
    static_cast<void>(new_collection());
    say("Collection added");
}

int Viewport::new_collection() {
    // Inside the collection selected, otherwise the active one.
    int parent = active_collection_index();
    if (cursor >= 0 && cursor < object_count() &&
        selected_objects.contains(cursor) &&
        scene.objects[static_cast<std::size_t>(cursor)].kind ==
            dcc::PreviewNodeKind::collection &&
        object_deleted[static_cast<std::size_t>(cursor)] == 0)
        parent = cursor;
    std::string name = "Collection";
    const auto taken = [this](const std::string &candidate) {
        for (std::size_t i = 0; i < scene.objects.size(); ++i)
            if (object_deleted[i] == 0 && scene.objects[i].name == candidate)
                return true;
        return false;
    };
    for (int n = 2; taken(name); ++n)
        name = "Collection " + std::to_string(n);
    scene.objects.push_back({name, 0, 0, parent,
                             dcc::PreviewNodeKind::collection,
                             dcc::PreviewObjectType::empty, false, false});
    const int index = register_new_object(name, nullptr, false, true);
    if (parent >= 0)
        expanded[static_cast<std::size_t>(parent)] = 1;
    active_collection = index;
    outliner_tree_changed();
    reveal(index);
    return index;
}

// Join: the other selected meshes into the active one, then the others go,
// all one undo step. As meshes each keeps its triangles and becomes a face
// set of its own (the active one's material serves them all); as voxels they
// are voxelized at the sculpt density across all of them and either joined
// or carved out of the active one, which then opens in voxel sculpt.
void Viewport::join_selected(JoinMode mode) {
    if (sculpt_on || paint.painting() || xf != Xf::none) {
        say(sculpt_on ? "Join works in Object mode: Y leaves sculpt"
                      : "Join works in Object mode");
        return;
    }
    if (models_dirty)
        rebuild_models();
    const auto is_mesh = [this](int object) {
        if (object < 0 || object >= object_count() ||
            object_deleted[static_cast<std::size_t>(object)] != 0)
            return false;
        const auto &node = scene.objects[static_cast<std::size_t>(object)];
        return node.kind == dcc::PreviewNodeKind::object &&
               node.type == dcc::PreviewObjectType::mesh &&
               node.draw_count != 0;
    };
    const int active = cursor;
    if (!is_mesh(active) || !selected_objects.contains(active)) {
        say("Join needs an active mesh: click the one the others join");
        return;
    }
    std::vector<int> parts;
    for (const int object : selected_objects)
        if (object != active && is_mesh(object))
            parts.push_back(object);
    if (parts.empty()) {
        say("Select the meshes to join, then the one they join last");
        return;
    }
    const auto &name = scene.objects[static_cast<std::size_t>(active)].name;
    std::vector<dcc::Mesh> meshes;
    std::vector<int> order{active};
    order.insert(order.end(), parts.begin(), parts.end());
    for (const int object : order) {
        auto mesh = world_mesh_of(object);
        if (!mesh) {
            say(scene.objects[static_cast<std::size_t>(object)].name +
                " has no triangles to join");
            return;
        }
        meshes.push_back(std::move(*mesh));
    }
    dcc::Mesh joined{dcc::MeshId{1}, name};
    dcc::SurfaceRegions regions;
    std::optional<dcc::SparseVoxelVolume> made;
    dcc::SymmetryFrame grid;
    bool join_limited = false;
    int join_across = 0;
    if (mode == JoinMode::mesh) {
        for (std::size_t k = 0; k < meshes.size(); ++k) {
            const auto offset =
                static_cast<std::uint32_t>(joined.vertices.size());
            joined.vertices.insert(joined.vertices.end(),
                                   meshes[k].vertices.begin(),
                                   meshes[k].vertices.end());
            for (const auto index : meshes[k].indices)
                joined.indices.push_back(index + offset);
            regions.face_sets.insert(regions.face_sets.end(),
                                     meshes[k].indices.size() / 3,
                                     static_cast<std::uint32_t>(k + 1));
        }
    } else {
        // Voxels go in the active object's rigid frame, where its sculpt
        // keeps them: moving or turning it afterwards leaves them be.
        grid =
            symmetry_frame_of(object_model[static_cast<std::size_t>(active)]);
        for (auto &mesh : meshes)
            mesh = mesh_into_frame(std::move(mesh), grid);
        dcc::Vec3 low{std::numeric_limits<float>::max(),
                      std::numeric_limits<float>::max(),
                      std::numeric_limits<float>::max()};
        dcc::Vec3 high{-low.x, -low.y, -low.z};
        for (const auto &mesh : meshes)
            for (const auto &vertex : mesh.vertices) {
                const auto p = vertex.position;
                low = {std::min(low.x, p.x), std::min(low.y, p.y),
                       std::min(low.z, p.z)};
                high = {std::max(high.x, p.x), std::max(high.y, p.y),
                        std::max(high.z, p.z)};
            }
        // Each part asks for the cell it would be sculpted at on its own, or
        // its own triangles' size where they already carry finer detail (a
        // part sculpted before comes back as triangles about one of its
        // voxels across); the finest wins, within a budget on the combined
        // bounds. A count across the combined bounds instead gave each part
        // only its share of it, and parts set apart lost the most.
        std::vector<float> wanted;
        wanted.reserve(meshes.size());
        for (const auto &mesh : meshes) {
            dcc::Vec3 part_low{std::numeric_limits<float>::max(),
                               std::numeric_limits<float>::max(),
                               std::numeric_limits<float>::max()};
            dcc::Vec3 part_high{-part_low.x, -part_low.y, -part_low.z};
            for (const auto &vertex : mesh.vertices) {
                const auto p = vertex.position;
                part_low = {std::min(part_low.x, p.x),
                            std::min(part_low.y, p.y),
                            std::min(part_low.z, p.z)};
                part_high = {std::max(part_high.x, p.x),
                             std::max(part_high.y, p.y),
                             std::max(part_high.z, p.z)};
            }
            float part_voxel =
                std::max({part_high.x - part_low.x, part_high.y - part_low.y,
                          part_high.z - part_low.z}) /
                static_cast<float>(sculpt_resolution);
            // The median edge, over at most 4096 triangles spread evenly.
            const std::size_t triangles = mesh.indices.size() / 3;
            const std::size_t stride =
                std::max<std::size_t>(1, triangles / 4096);
            std::vector<float> edges;
            edges.reserve(triangles / stride + 1);
            for (std::size_t t = 0; t < triangles; t += stride) {
                const auto a = mesh.vertices[mesh.indices[t * 3]].position;
                const auto b = mesh.vertices[mesh.indices[t * 3 + 1]].position;
                const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
                const float edge = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (edge > 0.F && std::isfinite(edge))
                    edges.push_back(edge);
            }
            if (!edges.empty()) {
                const auto middle =
                    edges.begin() +
                    static_cast<std::ptrdiff_t>(edges.size() / 2);
                std::nth_element(edges.begin(), middle, edges.end());
                part_voxel = std::min(part_voxel, *middle);
            }
            wanted.push_back(part_voxel);
        }
        const float combined[]{high.x - low.x, high.y - low.y, high.z - low.z};
        const auto chosen = dcc::join_voxel_size(wanted, combined);
        const float voxel = chosen.voxel;
        if (!(voxel > 0.F) || !std::isfinite(voxel)) {
            say("Cannot voxelize these meshes: their bounds are empty");
            return;
        }
        join_limited = chosen.limited;
        join_across = static_cast<int>(std::lround(
            std::max({combined[0], combined[1], combined[2]}) / voxel));
        const bool carve = mode == JoinMode::voxel_carve;
        try {
            run_blocking(
                carve ? "Carving " + name : "Joining as voxels",
                [&](LoadState &state) {
                    state.set_stage("Voxelizing " + name);
                    auto volume = dcc::SparseVoxelVolume::voxelize(
                        meshes.front(), voxel);
                    for (std::size_t k = 1; k < meshes.size(); ++k) {
                        state.set_stage((carve ? "Carving " : "Joining ") +
                                        scene
                                            .objects[static_cast<std::size_t>(
                                                parts[k - 1])]
                                            .name);
                        const auto part =
                            dcc::SparseVoxelVolume::voxelize(meshes[k], voxel);
                        if (carve)
                            volume.boolean_subtract(part);
                        else
                            volume.boolean_union(part);
                    }
                    state.set_stage("Extracting the surface");
                    joined = mesh_out_of_frame(
                        volume.extract_surface(dcc::MeshId{1}, name), grid);
                    made = std::move(volume);
                });
        } catch (const std::exception &error) {
            say(std::string("Join failed: ") + error.what());
            return;
        }
        if (joined.indices.empty()) {
            say(carve ? "Nothing of " + name + " is left after carving"
                      : "The joined volume has no surface");
            return;
        }
    }
    begin_undo_group();
    const bool written =
        replace_object_mesh(active, joined, {}, std::move(regions));
    if (written) {
        selected_objects.clear();
        selected_objects.insert(parts.begin(), parts.end());
        delete_selected(false);
        selected_objects.clear();
        selected_objects.insert(active);
        cursor = active;
    }
    end_undo_group();
    if (!written) {
        say("Join could not write the joined geometry");
        return;
    }
    const auto count = std::to_string(parts.size());
    if (mode == JoinMode::mesh) {
        say(count + " joined into " + name + "   Ctrl+Z undoes");
        return;
    }
    // The sculpt starts from the volume just made, not a second voxelization
    // of the mesh extracted from it.
    join_volume = std::move(made);
    join_volume_frame = grid;
    join_volume_object = active;
    sculpt_key(SDLK_y, false, false, false);
    join_volume.reset();
    join_volume_object = -1;
    if (sculpt_on && !surface_mode && sculpt && sculpt_object == active) {
        sculpt_opened_by_join = true;
        // The density shown, and kept by D and Ctrl+R, is the join's.
        sculpt_resolution = std::max(1, join_across);
        sculpt_density_explicit = true;
        say(count +
            (mode == JoinMode::voxel_carve ? " carved from "
                                           : " joined into ") +
            name + " as voxels, " + std::to_string(join_across) + " across" +
            (join_limited ? " (capped: set the parts closer for more detail)"
                          : "") +
            "   Ctrl+Z undoes");
    }
    // Otherwise the sculpt said why it did not open, and the join stands.
}

void Viewport::apply_transform(ApplyPart part) {
    if (sculpt_on || paint.painting() || xf != Xf::none || mesh_edit ||
        edit_mode || retopo.on) {
        say("Apply works in Object mode");
        return;
    }
    if (models_dirty)
        rebuild_models();
    const auto is_mesh = [this](int object) {
        if (object < 0 || object >= object_count() ||
            object_deleted[static_cast<std::size_t>(object)] != 0)
            return false;
        const auto &node = scene.objects[static_cast<std::size_t>(object)];
        return node.kind == dcc::PreviewNodeKind::object &&
               node.type == dcc::PreviewObjectType::mesh &&
               node.draw_count != 0;
    };
    std::vector<int> targets;
    for (const int object : selected_objects)
        if (is_mesh(object))
            targets.push_back(object);
    if (targets.empty()) {
        say("Select a mesh to apply its transform");
        return;
    }
    // Parents before their children, so a child applies against the
    // transform its parent was just left with.
    const auto depth = [this](int object) {
        int d = 0;
        for (int walk = scene.objects[static_cast<std::size_t>(object)].parent;
             walk >= 0 && d < object_count();
             walk = scene.objects[static_cast<std::size_t>(walk)].parent)
            ++d;
        return d;
    };
    std::ranges::stable_sort(targets, {}, depth);
    for (const int object : targets)
        if (object_relief(object) != nullptr) {
            say(scene.objects[static_cast<std::size_t>(object)].name +
                " has relief paint, which lives in its own space: bake or "
                "clear it before applying");
            return;
        }
    const auto children_of = [this](int object) {
        std::vector<int> out;
        for (int i = 0; i < object_count(); ++i)
            if (scene.objects[static_cast<std::size_t>(i)].parent == object &&
                object_deleted[static_cast<std::size_t>(i)] == 0)
                out.push_back(i);
        return out;
    };
    int applied = 0;
    begin_undo_group();
    for (const int object : targets) {
        if (models_dirty)
            rebuild_models();
        const auto i = static_cast<std::size_t>(object);
        const auto xform = object_xform[i];
        const auto centre = object_frames[i].center;
        const auto local = local_matrix(xform, centre);
        // F: what goes into the vertices. The object keeps local * F^-1.
        Mat4 baked;
        switch (part) {
        case ApplyPart::all:
            baked = local;
            break;
        case ApplyPart::rotation_scale:
            baked = local;
            baked.m[12] -= xform.translation.x;
            baked.m[13] -= xform.translation.y;
            baked.m[14] -= xform.translation.z;
            break;
        case ApplyPart::scale:
            baked = local_matrix({{}, {}, xform.scale}, centre);
            break;
        case ApplyPart::location:
            baked.m[12] = xform.translation.x;
            baked.m[13] = xform.translation.y;
            baked.m[14] = xform.translation.z;
            break;
        }
        if (baked.m == Mat4{}.m)
            continue; // nothing of that part to apply
        const float det =
            baked.m[0] * (baked.m[5] * baked.m[10] - baked.m[9] * baked.m[6]) -
            baked.m[4] * (baked.m[1] * baked.m[10] - baked.m[9] * baked.m[2]) +
            baked.m[8] * (baked.m[1] * baked.m[6] - baked.m[5] * baked.m[2]);
        if (!(std::abs(det) > 1e-12F)) {
            say(scene.objects[i].name +
                " has a zero scale: give it some size before applying");
            continue;
        }
        const auto kept = mat4_multiply(local, inverse_affine(baked));
        // A child's local matrix becomes F * its own, which a rotated child
        // under an uneven scale cannot hold (shear): check before changing
        // anything.
        const auto children = children_of(object);
        bool sheared = false;
        for (const int child : children) {
            const auto c = static_cast<std::size_t>(child);
            const auto child_local = mat4_multiply(
                baked, local_matrix(object_xform[c], object_frames[c].center));
            if (!dcc::outliner_decompose(child_local.m,
                                         object_frames[c].center))
                sheared = true;
        }
        if (!dcc::outliner_decompose(kept.m, centre) || sheared) {
            say(scene.objects[i].name +
                ": its children are turned under an uneven scale, which "
                "they cannot keep; apply Location or Rotation & Scale on "
                "them first");
            continue;
        }
        // The geometry, every slot of it, through F.
        mesh_edit_object = object;
        if (!load_edited_mesh()) {
            say(scene.objects[i].name + " has no geometry to apply to");
            continue;
        }
        auto mesh = mesh_edit_data;
        // Per-vertex voxel paint travels with its vertices.
        std::vector<dcc::PreviewVertexMaterial> paint_of;
        if (!scene.vertex_materials.empty()) {
            std::map<std::uint32_t, std::uint32_t> remap;
            const auto &node = scene.objects[i];
            const auto first = static_cast<std::size_t>(node.first_draw);
            const auto last =
                std::min(first + node.draw_count, scene.draws.size());
            for (std::size_t d = first; d < last; ++d) {
                const auto &draw = scene.draws[d];
                const auto begin = static_cast<std::size_t>(draw.first_index);
                const auto end =
                    std::min(begin + draw.index_count, scene.indices.size());
                for (std::size_t k = begin; k < end; ++k) {
                    const auto source = scene.indices[k];
                    if (source >= scene.vertices.size())
                        continue;
                    if (remap.emplace(source, 0U).second)
                        paint_of.push_back(
                            source < scene.vertex_materials.size()
                                ? scene.vertex_materials[source]
                                : dcc::PreviewVertexMaterial{});
                }
            }
        }
        const auto normal_matrix = inverse_affine(baked);
        for (auto &vertex : mesh.vertices) {
            vertex.position = mat4_point(baked, vertex.position);
            // Normals through the inverse transpose.
            const auto &n = vertex.normal;
            const auto &q = normal_matrix.m;
            const dcc::Vec3 turned{q[0] * n.x + q[1] * n.y + q[2] * n.z,
                                   q[4] * n.x + q[5] * n.y + q[6] * n.z,
                                   q[8] * n.x + q[9] * n.y + q[10] * n.z};
            if (dot(turned, turned) > 1e-24F)
                vertex.normal = normalize(turned);
        }
        // A mirroring scale turns every triangle inside out; keep them
        // facing out.
        if (det < 0.F)
            for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
                std::swap(mesh.indices[t + 1], mesh.indices[t + 2]);
        if (!paint_of.empty()) {
            scene.vertex_materials.resize(scene.vertices.size(),
                                          dcc::PreviewVertexMaterial{});
            scene.vertex_materials.insert(scene.vertex_materials.end(),
                                          paint_of.begin(), paint_of.end());
        }
        install_edited_mesh(object, mesh, true);
        mesh_edit_object = -1;
        mesh_edit_draws.clear();
        mesh_edit_data = {};
        // New bounds, new pivots: every changed one is rebased so its local
        // matrix holds, the object to `kept` and its children to F times
        // theirs.
        const auto old_frames = object_frames;
        object_frames = compute_object_frames(scene);
        dcc::Transaction change;
        bool ok = true;
        for (std::size_t k = 0; k < object_frames.size() && ok; ++k) {
            Mat4 wanted;
            const bool is_child =
                std::ranges::find(children, static_cast<int>(k)) !=
                children.end();
            if (k == i)
                wanted = kept;
            else if (is_child)
                wanted =
                    mat4_multiply(baked, local_matrix(object_xform[k],
                                                      old_frames[k].center));
            else if (object_frames[k].center != old_frames[k].center &&
                     !is_identity(object_xform[k]))
                wanted = local_matrix(object_xform[k], old_frames[k].center);
            else
                continue;
            const auto held =
                dcc::outliner_decompose(wanted.m, object_frames[k].center);
            const auto id = bridge.id_at(k);
            if (!held || !id) {
                ok = false;
                break;
            }
            if (*held != object_xform[k])
                change.commands.emplace_back(
                    dcc::SetObjectTransform{id, *held});
        }
        if (!ok || (!change.commands.empty() && !bridge.commit(change))) {
            say("Apply could not keep " + scene.objects[i].name + " in place" +
                (ok ? ": " + bridge.last_error() : std::string{}));
            break;
        }
        if (!change.commands.empty())
            note_scene_edit();
        ++geometry_revision;
        models_dirty = true;
        sync_from_scene();
        ++applied;
    }
    end_undo_group();
    rebuild_channels();
    if (applied == 0)
        return;
    static constexpr const char *kPart[]{"All transforms", "Rotation & scale",
                                         "Scale", "Location"};
    say(std::string(kPart[static_cast<int>(part)]) + " applied to " +
        (applied == 1
             ? scene.objects[static_cast<std::size_t>(targets.front())].name
             : std::to_string(applied) + " objects") +
        "   Ctrl+Z undoes");
}

void Viewport::mirror_selection(int axis, bool copy) {
    if (sculpt_on || paint.painting() || xf != Xf::none || mesh_edit ||
        edit_mode || retopo.on) {
        say("Mirror works in Object mode");
        return;
    }
    if (axis < 0 || axis > 2)
        return;
    const auto a = static_cast<std::size_t>(axis);
    if (models_dirty)
        rebuild_models();
    const auto node_of = [this](int object) -> const dcc::PreviewObject & {
        return scene.objects[static_cast<std::size_t>(object)];
    };
    const auto is_mesh = [&](int object) {
        const auto &node = node_of(object);
        return node.kind == dcc::PreviewNodeKind::object &&
               node.type == dcc::PreviewObjectType::mesh &&
               node.draw_count != 0;
    };
    // The selection, the members of selected collections and every child:
    // collections themselves have no place of their own to mirror.
    const auto gather = [&] {
        std::vector<int> out;
        for (const int object : delete_targets(true))
            if (node_of(object).kind != dcc::PreviewNodeKind::collection)
                out.push_back(object);
        const auto depth = [&](int object) {
            int d = 0;
            for (int walk = node_of(object).parent;
                 walk >= 0 && d < object_count(); walk = node_of(walk).parent)
                ++d;
            return d;
        };
        // Parents before their children: a child is placed under its
        // parent's new transform.
        std::ranges::stable_sort(out, {}, depth);
        return out;
    };
    auto targets = gather();
    if (targets.empty()) {
        say("Select something to mirror");
        return;
    }
    for (const int object : targets)
        if (is_mesh(object) && object_relief(object) != nullptr) {
            say(node_of(object).name +
                " has relief paint, which lives in its own space: bake or "
                "clear it before mirroring");
            return;
        }
    const auto flip = [](std::size_t k, float through) {
        Mat4 m;
        m.m[k * 5] = -1.F;
        m.m[12 + k] = 2.F * through;
        return m;
    };
    // The new local matrix of every target, from the world as it stands:
    // the world placement reflected (M W), the geometry reflected in the
    // object's own space about its pivot (R) so the two reflections cancel
    // into an ordinary turn, and the parent's own new placement taken out.
    struct Plan {
        int object;
        Mat4 reflect; // R, in the object's own space
        Mat4 local;   // the new local matrix
    };
    const auto plan = [&](dcc::Vec3 pivot) {
        const float through = axis == 0   ? pivot.x
                              : axis == 1 ? pivot.y
                                          : pivot.z;
        const auto mirror = flip(a, through);
        std::map<int, Mat4> world;
        std::vector<Plan> out;
        for (const int object : targets) {
            const auto i = static_cast<std::size_t>(object);
            const auto &w = object_model[i];
            // Meshes reflect across their own axis nearest the mirror's, so
            // an unturned mesh stays unturned. Lights, cameras and empties
            // across X, which keeps their forward (-Z) and up (Y) axes.
            std::size_t k = 0;
            if (is_mesh(object)) {
                float best = -1.F;
                for (std::size_t c = 0; c < 3; ++c) {
                    const dcc::Vec3 col{w.m[c * 4], w.m[c * 4 + 1],
                                        w.m[c * 4 + 2]};
                    const float len = std::sqrt(dot(col, col));
                    const float along =
                        len > 0.F ? std::abs(w.m[c * 4 + a]) / len : 0.F;
                    if (along > best) {
                        best = along;
                        k = c;
                    }
                }
            }
            const auto centre = object_frames[i].center;
            const auto reflect = flip(k, k == 0   ? centre.x
                                         : k == 1 ? centre.y
                                                  : centre.z);
            const auto mirrored =
                mat4_multiply(mat4_multiply(mirror, w), reflect);
            world[object] = mirrored;
            const int parent = node_of(object).parent;
            Mat4 parent_world;
            if (parent >= 0) {
                const auto found = world.find(parent);
                parent_world =
                    found != world.end()
                        ? found->second
                        : object_model[static_cast<std::size_t>(parent)];
            }
            out.push_back(
                {object, reflect,
                 mat4_multiply(inverse_affine(parent_world), mirrored)});
        }
        return out;
    };
    const auto pivot = [&] {
        if (mirror_about_origin)
            return dcc::Vec3{};
        dcc::Vec3 low{std::numeric_limits<float>::max(),
                      std::numeric_limits<float>::max(),
                      std::numeric_limits<float>::max()};
        dcc::Vec3 high{-low.x, -low.y, -low.z};
        const auto grow = [&](dcc::Vec3 p) {
            low = {std::min(low.x, p.x), std::min(low.y, p.y),
                   std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y),
                    std::max(high.z, p.z)};
        };
        for (const int object : targets) {
            const auto &w = object_model[static_cast<std::size_t>(object)];
            if (is_mesh(object)) {
                const auto shape = object_shape(object);
                if (shape[0] > 0.F) {
                    grow({shape[2], shape[3], shape[4]});
                    grow({shape[5], shape[6], shape[7]});
                    continue;
                }
            }
            grow({w.m[12], w.m[13], w.m[14]});
        }
        return dcc::Vec3{0.5F * (low.x + high.x), 0.5F * (low.y + high.y),
                         0.5F * (low.z + high.z)};
    }();
    // Every new transform must be one an object can hold (no shear, which
    // a parent scaled unevenly could force): checked before anything moves.
    for (const auto &p : plan(pivot))
        if (!dcc::outliner_decompose(
                p.local.m,
                object_frames[static_cast<std::size_t>(p.object)].center)) {
            say(node_of(p.object).name +
                " sits under an unevenly scaled parent, so its mirror would "
                "be sheared; apply the parent's scale first");
            return;
        }
    begin_undo_group();
    if (copy) {
        const auto before = object_count();
        duplicate_selection();
        if (object_count() == before) {
            end_undo_group();
            return;
        }
        if (models_dirty)
            rebuild_models();
        targets = gather();
    }
    const auto plans = plan(pivot);
    int mirrored = 0;
    for (const auto &p : plans) {
        const auto i = static_cast<std::size_t>(p.object);
        if (!is_mesh(p.object))
            continue;
        mesh_edit_object = p.object;
        if (!load_edited_mesh()) {
            mesh_edit_object = -1;
            continue;
        }
        auto mesh = mesh_edit_data;
        // Per-vertex voxel paint travels with its vertices, as Apply carries
        // it.
        std::vector<dcc::PreviewVertexMaterial> paint_of;
        if (!scene.vertex_materials.empty()) {
            std::map<std::uint32_t, std::uint32_t> remap;
            const auto &node = scene.objects[i];
            const auto first = static_cast<std::size_t>(node.first_draw);
            const auto last =
                std::min(first + node.draw_count, scene.draws.size());
            for (std::size_t d = first; d < last; ++d) {
                const auto &draw = scene.draws[d];
                const auto begin = static_cast<std::size_t>(draw.first_index);
                const auto end =
                    std::min(begin + draw.index_count, scene.indices.size());
                for (std::size_t k = begin; k < end; ++k) {
                    const auto source = scene.indices[k];
                    if (source >= scene.vertices.size())
                        continue;
                    if (remap.emplace(source, 0U).second)
                        paint_of.push_back(
                            source < scene.vertex_materials.size()
                                ? scene.vertex_materials[source]
                                : dcc::PreviewVertexMaterial{});
                }
            }
        }
        // A reflection is its own inverse transpose: normals flip on the
        // same axis as positions, and the winding turns back outward.
        std::size_t k = 0;
        while (k < 2 && p.reflect.m[k * 5] > 0.F)
            ++k;
        for (auto &vertex : mesh.vertices) {
            vertex.position = mat4_point(p.reflect, vertex.position);
            auto &n = vertex.normal;
            (k == 0 ? n.x : k == 1 ? n.y : n.z) *= -1.F;
        }
        for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
            std::swap(mesh.indices[t + 1], mesh.indices[t + 2]);
        if (!paint_of.empty()) {
            scene.vertex_materials.resize(scene.vertices.size(),
                                          dcc::PreviewVertexMaterial{});
            scene.vertex_materials.insert(scene.vertex_materials.end(),
                                          paint_of.begin(), paint_of.end());
        }
        install_edited_mesh(p.object, mesh, true);
        mesh_edit_object = -1;
        mesh_edit_draws.clear();
        mesh_edit_data = {};
        // A stored voxel volume is of the unmirrored shape, and its bounds
        // match the mirrored one's: drop it, or the next sculpt would bring
        // the old side back. Sculpting revoxelizes from the mirrored mesh.
        voxel_records.erase(scene.objects[i].name);
        ++geometry_revision;
    }
    // New bounds, new pivots: every target to its planned matrix, every
    // other object whose pivot moved kept where it was.
    const auto old_frames = object_frames;
    object_frames = compute_object_frames(scene);
    dcc::Transaction change;
    bool ok = true;
    for (std::size_t k = 0; k < object_frames.size() && ok; ++k) {
        Mat4 wanted;
        const auto planned =
            std::ranges::find(plans, static_cast<int>(k), &Plan::object);
        if (planned != plans.end())
            wanted = planned->local;
        else if (object_frames[k].center != old_frames[k].center &&
                 !is_identity(object_xform[k]))
            wanted = local_matrix(object_xform[k], old_frames[k].center);
        else
            continue;
        const auto held =
            dcc::outliner_decompose(wanted.m, object_frames[k].center);
        const auto id = bridge.id_at(k);
        if (!held || !id) {
            ok = false;
            break;
        }
        if (*held != object_xform[k]) {
            change.commands.emplace_back(dcc::SetObjectTransform{id, *held});
            if (planned != plans.end())
                ++mirrored;
        } else if (planned != plans.end()) {
            ++mirrored; // its geometry alone carried the mirror
        }
    }
    if (!ok || (!change.commands.empty() && !bridge.commit(change))) {
        end_undo_group();
        say("Mirror could not place the selection" +
            (ok ? ": " + bridge.last_error() : std::string{}) +
            "   Ctrl+Z undoes what it did");
        return;
    }
    if (!change.commands.empty())
        note_scene_edit();
    models_dirty = true;
    sync_from_scene();
    end_undo_group();
    rebuild_channels();
    say(std::string(copy ? "Mirrored copy across " : "Mirrored across ") +
        "XYZ"[a] +
        (mirror_about_origin ? " (world origin): " : " (selection centre): ") +
        std::to_string(mirrored) + (mirrored == 1 ? " object" : " objects") +
        "   Ctrl+Z undoes");
}

void Viewport::delete_selected(bool hierarchy) {
    const auto targets = delete_targets(hierarchy);
    if (targets.empty()) {
        say("Nothing selected to delete");
        return;
    }
    // What stays moves up to the nearest parent that stays, where the deleted
    // row was and in its order, with its own transform changing to keep it
    // where it is on screen.
    const auto gone = [&targets](int object) {
        return std::ranges::find(targets, object) != targets.end();
    };
    std::vector<int> released;
    for (int i = 0; i < static_cast<int>(scene.objects.size()); ++i)
        if (object_deleted[static_cast<std::size_t>(i)] == 0 && !gone(i) &&
            gone(scene.objects[static_cast<std::size_t>(i)].parent))
            released.push_back(i);
    std::ranges::stable_sort(released, {}, [this](int object) {
        return scene.objects[static_cast<std::size_t>(object)].sibling_order;
    });
    auto places = outliner_places();
    dcc::Transaction removal;
    struct Lift {
        int object, parent, before;
    };
    std::vector<Lift> lifts;
    if (!released.empty()) {
        rebuild_models();
        for (const int object : released) {
            const auto index = static_cast<std::size_t>(object);
            int top = scene.objects[index].parent;
            int stays = scene.objects[static_cast<std::size_t>(top)].parent;
            while (stays >= 0 && gone(stays)) {
                top = stays;
                stays = scene.objects[static_cast<std::size_t>(stays)].parent;
            }
            const Mat4 now = object_model[static_cast<std::size_t>(
                scene.objects[index].parent)];
            const Mat4 into =
                stays >= 0 ? object_model[static_cast<std::size_t>(stays)]
                           : Mat4{};
            if (now.m != into.m) {
                const auto local =
                    mat4_multiply(inverse_affine(into), object_model[index]);
                const auto held = dcc::outliner_decompose(
                    local.m, index < object_frames.size()
                                 ? object_frames[index].center
                                 : dcc::Vec3{});
                const auto id = bridge.id_at(index);
                if (!held || !id) {
                    say(scene.objects[index].name +
                        " cannot keep its place; use Delete Hierarchy");
                    return;
                }
                removal.commands.emplace_back(
                    dcc::SetObjectTransform{id, *held});
            }
            lifts.push_back({object, stays, top});
        }
        for (const auto &lift : lifts)
            static_cast<void>(dcc::preview_place(scene, lift.object,
                                                 lift.parent, lift.before));
    }
    int unbound = 0;
    for (const int object : targets) {
        const auto id = bridge.id_at(static_cast<std::size_t>(object));
        if (!id) {
            ++unbound;
            continue;
        }
        removal.commands.emplace_back(dcc::DeleteObject{id});
    }
    if (removal.commands.empty()) {
        for (std::size_t i = 0; i < places.size(); ++i) {
            scene.objects[i].parent = places[i].parent;
            scene.objects[i].sibling_order = places[i].order;
        }
        say("Cannot delete: no transactional identity for the selection");
        return;
    }
    if (!bridge.commit(removal)) {
        for (std::size_t i = 0; i < places.size(); ++i) {
            scene.objects[i].parent = places[i].parent;
            scene.objects[i].sibling_order = places[i].order;
        }
        say("Delete rejected: " + bridge.last_error());
        return;
    }
    note_scene_edit();
    if (!released.empty()) {
        outliner_undo.push_back(std::move(places));
        outliner_redo.clear();
        if (!undo_kinds.empty())
            undo_kinds.back() = UndoKind::collection_delete;
        rebuild_outliner_tree();
    }
    // sync_from_scene is what turns "absent from the transactional scene" into
    // the display tombstone, so undo restores the object with no extra work.
    sync_from_scene();
    if (adjust_object >= 0 && std::find(targets.begin(), targets.end(),
                                        adjust_object) != targets.end()) {
        adjust_object = -1;
        adjust_open = false;
    }
    selected_objects.clear();
    for (int i = 0; i < static_cast<int>(scene.objects.size()); ++i)
        if (object_deleted[static_cast<std::size_t>(i)] == 0) {
            cursor = i;
            break;
        }
    if (cursor >= 0 && cursor < static_cast<int>(scene.objects.size()) &&
        object_deleted[static_cast<std::size_t>(cursor)] == 0)
        selected_objects.insert(cursor);
    clamp_outliner();
    const auto note =
        std::to_string(targets.size()) + " deleted   Ctrl+Z undoes";
    say(unbound == 0 ? note
                     : note + ", " + std::to_string(unbound) + " skipped");
}

} // namespace formwright_viewport
