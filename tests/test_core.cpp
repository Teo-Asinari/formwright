#include "dcc/core.hpp"
#include "scratch_path.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <type_traits>

using namespace dcc;
void require(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

int main() {
    static_assert(!std::is_same_v<MeshId, MaterialId>);
    const auto journal_path = dcc::test::scratch_path("formwright_core_test");
    Journal journal{journal_path};
    History history{{}, journal};
    const auto mesh = history.scene().allocate_id<MeshId>();
    const auto material = history.scene().allocate_id<MaterialId>();
    const auto image = history.scene().allocate_id<ImageId>();
    const auto object = history.scene().allocate_id<ObjectId>();
    Transaction create{{CreateMesh{{mesh, "Body"}},
                        CreateMaterial{{material, "Clay"}},
                        CreateImage{{image, "Albedo", 1024, 1024}},
                        CreateObject{{object, "Sculpt", mesh, material}}}};
    require(!history.commit(create), "create transaction failed");
    const std::vector<std::uint8_t> pixel{1, 2, 3, 4};
    require(!history.commit({{WriteImageRegion{image, {2, 3, 1, 1}, pixel}}}),
            "image write failed");
    require(history.scene().images().at(image).pixels->read_region(
                {2, 3, 1, 1}) == pixel,
            "image pixels missing");
    require(!history.undo(), "image undo failed");
    require(history.scene().images().at(image).pixels->read_region(
                {2, 3, 1, 1}) == std::vector<std::uint8_t>(4),
            "image undo did not restore pixels");
    require(!history.redo(), "image redo failed");
    const auto created = history.scene().canonical_state();
    require(history.scene().objects().at(object).mesh == mesh,
            "mesh ownership missing");
    require(!history.commit({{RenameObject{object, "Hero"}}}),
            "rename failed");
    require(history.scene().objects().at(object).name == "Hero",
            "rename not applied");
    require(!history.undo() &&
                history.scene().objects().at(object).name == "Sculpt",
            "undo failed");
    require(!history.redo() &&
                history.scene().objects().at(object).name == "Hero",
            "redo failed");

    const auto before = history.scene().canonical_state();
    Transaction invalid{{RenameObject{object, "Changed"}, DeleteMesh{mesh}}};
    auto error = history.commit(invalid);
    require(error && error->command_index == 1,
            "invalid transaction not diagnosed");
    require(history.scene().canonical_state() == before,
            "validation was not atomic");

    auto recovered = History::recover(journal);
    require(recovered.scene().canonical_state() ==
                history.scene().canonical_state(),
            "journal recovery differs");
    require(recovered.scene().images().at(image).pixels->read_region(
                {2, 3, 1, 1}) == pixel,
            "journal recovery lost image pixels");
    require(serialize(deserialize(serialize(create))) == serialize(create),
            "codec not canonical");

    const auto cube_id = history.scene().allocate_id<MeshId>();
    const auto cube = make_cube_mesh(cube_id);
    require(cube.vertices.size() == 24 && cube.indices.size() == 36,
            "cube topology incorrect");
    require(!history.commit({{CreateMesh{cube}}}), "cube geometry rejected");
    require(serialize(deserialize(serialize({{CreateMesh{cube}}}))) ==
                serialize({{CreateMesh{cube}}}),
            "geometry codec not canonical");
    Transform moved{{1, 2, 3}, {.1F, .2F, .3F}, {2, 2, 2}};
    require(!history.commit({{SetObjectTransform{object, moved}}}),
            "transform mutation failed");
    require(history.scene().objects().at(object).transform == moved,
            "transform not applied");
    require(!history.undo() &&
                history.scene().objects().at(object).transform == Transform{},
            "transform undo failed");
    Mesh bad = make_cube_mesh(history.scene().allocate_id<MeshId>());
    bad.indices.back() = 999;
    require(history.commit({{CreateMesh{bad}}}).has_value(),
            "out-of-range index accepted");
    Transform invalid_transform{};
    invalid_transform.scale.x = 0;
    require(history.commit({{SetObjectTransform{object, invalid_transform}}})
                .has_value(),
            "zero scale accepted");
    const auto legacy = deserialize("CM,77,4f6c64;CO,78,77,0,4f6c64");
    Scene legacy_scene;
    require(!legacy_scene.apply(legacy),
            "legacy v1 journal commands rejected");

    {
        std::ofstream tail(journal_path, std::ios::app | std::ios::binary);
        tail << "CO,999";
    }
    auto crash_recovered = History::recover(journal);
    require(crash_recovered.scene().canonical_state() ==
                history.scene().canonical_state(),
            "torn tail not ignored");
    require(created.find("M " + std::to_string(mesh.value)) !=
                std::string::npos,
            "stable ID absent");
    History failed_durability{{},
                              Journal{std::filesystem::temp_directory_path()}};
    bool journal_failed = false;
    try {
        (void)failed_durability.commit({{CreateMesh{{MeshId{1}, "Nope"}}}});
    } catch (const std::runtime_error &) {
        journal_failed = true;
    }
    require(journal_failed && failed_durability.scene().meshes().empty(),
            "journal failure exposed uncommitted state");
    dcc::test::remove_scratch(journal_path);

    // An image's size is bounded before anything is allocated: the fuzzer's
    // 18-byte "create image" once asked for about 5 GB.
    bool oversized_rejected = false;
    try {
        (void)deserialize("CI,2,549269,2269,,");
    } catch (const std::exception &) {
        oversized_rejected = true;
    }
    require(oversized_rejected, "an oversized image decoded");
    Scene images;
    require(images
                .apply({{CreateImage{
                    {ImageId{1}, "Huge", kMaxImageDimension + 1U, 1U}}}})
                .has_value(),
            "an over-wide image was created");
    require(images
                .apply({{CreateImage{{ImageId{1}, "Tall", kMaxImageDimension,
                                      kMaxImageDimension}}}})
                .has_value(),
            "an image over the pixel budget was created");
    require(!images.apply({{CreateImage{{ImageId{1}, "Fine", 4096U, 4096U}}}})
                 .has_value(),
            "a 4K image was refused");
    std::cout << "transactional core tests passed\n";
}
