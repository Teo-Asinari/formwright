#include "dcc/scene_bridge.hpp"
#include "scratch_path.hpp"

#include <iostream>
#include <stdexcept>

using namespace dcc;

namespace {

void require(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

// Opening a file ingests its objects as one journalled transaction. That is
// not an edit the user made, so undo must not reach it: it used to, and
// Ctrl+Z past the user's own edits deleted every object in the scene.
void undo_cannot_reach_the_ingest() {
    const auto preview = make_cube_preview();
    SceneBridge bridge;
    bridge.attach(preview, {});
    const auto ingested = bridge.history().scene().objects().size();
    require(ingested == preview.objects.size(),
            "attach did not ingest every preview object");
    require(bridge.history().undo_size() == 0,
            "the ingest is on the undo stack");
    require(!bridge.undo(), "undo past the ingest succeeded");
    require(bridge.history().scene().objects().size() == ingested,
            "undo removed ingested objects");
}

// The user's own edits stay undoable, and undo stops where the file began.
void edits_after_the_ingest_undo_to_it() {
    const auto preview = make_cube_preview();
    SceneBridge bridge;
    bridge.attach(preview, {});
    const auto id = bridge.id_at(0);
    Transform moved;
    moved.translation = {1.F, 2.F, 3.F};
    require(bridge.commit({{SetObjectTransform{id, moved}}}),
            "a move was rejected");
    require(bridge.undo(), "the move could not be undone");
    const auto &objects = bridge.history().scene().objects();
    require(objects.at(id).transform == Transform{},
            "undo did not restore the loaded pose");
    require(objects.size() == preview.objects.size(),
            "undoing the move removed objects");
    require(!bridge.undo(), "a second undo went past the ingest");
    require(bridge.redo(), "the move could not be redone");
    require(bridge.history().scene().objects().at(id).transform == moved,
            "redo did not restore the move");
}

// A journal-backed session renamed an object while the viewport was closed
// (as formwright_cli does). Reopening the same file must bind the object to
// itself by the name it was created under, not re-ingest it as a stranger
// because its current name no longer matches the file.
void a_rename_while_closed_still_binds() {
    auto preview = make_cube_preview();
    // A second, geometry-less object, so two names can be swapped.
    preview.objects.push_back({"Empty", 0, 0, -1, PreviewNodeKind::object,
                               PreviewObjectType::empty});
    const auto journal = dcc::test::scratch_path("formwright_bridge_rebind");
    ObjectId first{}, second{};
    {
        SceneBridge bridge;
        bridge.attach(preview, journal);
        first = bridge.id_at(0);
        second = bridge.id_at(1);
    }
    require(first && second, "the ingest did not assign IDs");
    {
        // Another process, straight on the journal.
        auto other = History::recover(Journal{journal});
        require(!other.commit({{RenameObject{first, "Renamed"}}}),
                "the out-of-process rename was rejected");
    }
    SceneBridge reopened;
    reopened.attach(preview, journal);
    require(reopened.id_at(0) == first, "a renamed object did not rebind");
    require(reopened.id_at(1) == second,
            "an untouched object lost its binding");
    require(reopened.history().scene().objects().size() ==
                preview.objects.size(),
            "the renamed object was ingested a second time");
    require(reopened.history().scene().objects().at(first).name == "Renamed",
            "the rename was lost");

    // Two objects swapping names: current-name matching would cross them.
    {
        auto other = History::recover(Journal{journal});
        const auto first_name = preview.objects[1].name;
        const auto second_name = std::string("Renamed");
        require(!other.commit({{RenameObject{first, first_name},
                                RenameObject{second, second_name}}}),
                "the swap was rejected");
    }
    SceneBridge swapped;
    swapped.attach(preview, journal);
    require(swapped.id_at(0) == first && swapped.id_at(1) == second,
            "swapped names crossed the bindings");
    dcc::test::remove_scratch(journal);
}

// A project keeps a deleted object, with its persistent ID, while its saved
// scene has dropped it. When that was the newest object, its ID was the next
// one allocated: adding an object then brought the deleted one back under
// the new object's name.
void a_deleted_objects_id_is_never_reused() {
    auto preview = make_cube_preview();
    preview.objects.resize(1);
    preview.objects.push_back(preview.objects.front());
    preview.objects[0].name = "Kept";
    preview.objects[0].persistent_id = 1;
    preview.objects[1].name = "Deleted";
    preview.objects[1].persistent_id = 2;
    Scene saved;
    require(!saved.apply({{CreateObject{Object{
                ObjectId{1}, "Kept", std::nullopt, std::nullopt, {}}}}}),
            "the saved scene could not be built");
    SceneBridge bridge;
    bridge.attach(preview, {}, &saved);
    preview.objects.push_back(preview.objects.front());
    const auto id = bridge.create_object(2, "New");
    require(id.has_value(), "the new object was not created");
    require(id->value != 1 && id->value != 2,
            "the new object took an ID a loaded object holds");
    require(bridge.id_at(1).value == 2, "the deleted object was rebound");
    require(!bridge.history().scene().objects().contains(ObjectId{2}),
            "the deleted object came back");
}

} // namespace

int main() {
    undo_cannot_reach_the_ingest();
    edits_after_the_ingest_undo_to_it();
    a_rename_while_closed_still_binds();
    a_deleted_objects_id_is_never_reused();
    std::cout << "scene bridge tests passed\n";
}
