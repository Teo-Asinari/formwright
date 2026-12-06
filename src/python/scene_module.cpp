#include "dcc/core.hpp"

#include <nanobind/nanobind.h>
#include <nanobind/stl/filesystem.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nb = nanobind;

namespace {

class PyTransaction {
  public:
    PyTransaction() = default;
    explicit PyTransaction(dcc::Transaction value)
        : value_(std::move(value)) {}

    void create_mesh(dcc::MeshId id, std::string name) {
        value_.commands.emplace_back(dcc::CreateMesh{{id, std::move(name)}});
    }
    void create_cube(dcc::MeshId id, std::string name) {
        value_.commands.emplace_back(
            dcc::CreateMesh{dcc::make_cube_mesh(id, std::move(name))});
    }
    void create_material(dcc::MaterialId id, std::string name) {
        value_.commands.emplace_back(
            dcc::CreateMaterial{{id, std::move(name)}});
    }
    void create_image(dcc::ImageId id, std::string name, std::uint32_t width,
                      std::uint32_t height) {
        value_.commands.emplace_back(
            dcc::CreateImage{{id, std::move(name), width, height}});
    }
    void write_image_region(dcc::ImageId id, std::uint32_t x, std::uint32_t y,
                            std::uint32_t width, std::uint32_t height,
                            std::vector<std::uint8_t> rgba) {
        value_.commands.emplace_back(
            dcc::WriteImageRegion{id, {x, y, width, height}, std::move(rgba)});
    }
    void create_object(dcc::ObjectId id, std::string name,
                       std::optional<dcc::MeshId> mesh,
                       std::optional<dcc::MaterialId> material) {
        value_.commands.emplace_back(
            dcc::CreateObject{{id, std::move(name), mesh, material}});
    }
    void delete_mesh(dcc::MeshId id) {
        value_.commands.emplace_back(dcc::DeleteMesh{id});
    }
    void delete_material(dcc::MaterialId id) {
        value_.commands.emplace_back(dcc::DeleteMaterial{id});
    }
    void delete_image(dcc::ImageId id) {
        value_.commands.emplace_back(dcc::DeleteImage{id});
    }
    void delete_object(dcc::ObjectId id) {
        value_.commands.emplace_back(dcc::DeleteObject{id});
    }
    void rename_object(dcc::ObjectId id, std::string name) {
        value_.commands.emplace_back(dcc::RenameObject{id, std::move(name)});
    }
    void set_object_mesh(dcc::ObjectId id, std::optional<dcc::MeshId> mesh) {
        value_.commands.emplace_back(dcc::SetObjectMesh{id, mesh});
    }
    void set_object_material(dcc::ObjectId id,
                             std::optional<dcc::MaterialId> material) {
        value_.commands.emplace_back(dcc::SetObjectMaterial{id, material});
    }
    void set_object_transform(dcc::ObjectId id, dcc::Transform transform) {
        value_.commands.emplace_back(dcc::SetObjectTransform{id, transform});
    }
    [[nodiscard]] std::size_t size() const noexcept {
        return value_.commands.size();
    }
    [[nodiscard]] std::string encode() const { return dcc::serialize(value_); }
    static PyTransaction decode(const std::string &text) {
        return PyTransaction{dcc::deserialize(text)};
    }
    [[nodiscard]] const dcc::Transaction &native() const noexcept {
        return value_;
    }

  private:
    dcc::Transaction value_;
};

class PyScene {
  public:
    [[nodiscard]] dcc::MeshId allocate_mesh_id() {
        return scene_.allocate_id<dcc::MeshId>();
    }
    [[nodiscard]] dcc::MaterialId allocate_material_id() {
        return scene_.allocate_id<dcc::MaterialId>();
    }
    [[nodiscard]] dcc::ImageId allocate_image_id() {
        return scene_.allocate_id<dcc::ImageId>();
    }
    [[nodiscard]] dcc::ObjectId allocate_object_id() {
        return scene_.allocate_id<dcc::ObjectId>();
    }
    [[nodiscard]] std::optional<dcc::Error>
    validate(const PyTransaction &transaction) const {
        return scene_.validate(transaction.native());
    }
    [[nodiscard]] std::optional<dcc::Error>
    apply(const PyTransaction &transaction) {
        return scene_.apply(transaction.native());
    }
    [[nodiscard]] std::string canonical_state() const {
        return scene_.canonical_state();
    }
    [[nodiscard]] std::vector<dcc::Mesh> meshes() const {
        return values(scene_.meshes());
    }
    [[nodiscard]] std::vector<dcc::Material> materials() const {
        return values(scene_.materials());
    }
    [[nodiscard]] std::vector<dcc::Image> images() const {
        return values(scene_.images());
    }
    [[nodiscard]] std::vector<dcc::Object> objects() const {
        return values(scene_.objects());
    }
    dcc::Scene take() { return std::move(scene_); }

  private:
    template <class Map>
    static std::vector<typename Map::mapped_type> values(const Map &map) {
        std::vector<typename Map::mapped_type> result;
        result.reserve(map.size());
        for (const auto &[id, value] : map) {
            (void)id;
            result.push_back(value);
        }
        return result;
    }
    dcc::Scene scene_;
};

class PyHistory {
  public:
    PyHistory() = default;
    explicit PyHistory(const std::filesystem::path &journal)
        : history_({}, dcc::Journal{journal}) {}
    explicit PyHistory(dcc::History value) : history_(std::move(value)) {}

    [[nodiscard]] std::optional<dcc::Error>
    commit(const PyTransaction &transaction) {
        return history_.commit(transaction.native());
    }
    [[nodiscard]] std::optional<dcc::Error> undo() { return history_.undo(); }
    [[nodiscard]] std::optional<dcc::Error> redo() { return history_.redo(); }
    [[nodiscard]] std::string canonical_state() const {
        return history_.scene().canonical_state();
    }
    [[nodiscard]] std::size_t undo_size() const {
        return history_.undo_size();
    }
    [[nodiscard]] std::size_t redo_size() const {
        return history_.redo_size();
    }
    [[nodiscard]] dcc::MeshId allocate_mesh_id() {
        return history_.scene().allocate_id<dcc::MeshId>();
    }
    [[nodiscard]] dcc::MaterialId allocate_material_id() {
        return history_.scene().allocate_id<dcc::MaterialId>();
    }
    [[nodiscard]] dcc::ImageId allocate_image_id() {
        return history_.scene().allocate_id<dcc::ImageId>();
    }
    [[nodiscard]] dcc::ObjectId allocate_object_id() {
        return history_.scene().allocate_id<dcc::ObjectId>();
    }
    [[nodiscard]] std::vector<dcc::Object> objects() const {
        std::vector<dcc::Object> result;
        for (const auto &[id, object] : history_.scene().objects()) {
            (void)id;
            result.push_back(object);
        }
        return result;
    }
    static PyHistory recover(const std::filesystem::path &journal) {
        return PyHistory{dcc::History::recover(dcc::Journal{journal})};
    }

  private:
    dcc::History history_;
};

template <class Id> void bind_id(nb::module_ &module, const char *name) {
    nb::class_<Id>(module, name)
        .def(nb::init<std::uint64_t>(), nb::arg("value"))
        .def_ro("value", &Id::value)
        .def("__bool__", [](Id id) { return static_cast<bool>(id); })
        .def("__repr__", [name](Id id) {
            return std::string{name} + "(" + std::to_string(id.value) + ")";
        });
}

} // namespace

NB_MODULE(_andcc_scene, module) {
    module.doc() = "Transactional agent-native DCC scene API";
    bind_id<dcc::MeshId>(module, "MeshId");
    bind_id<dcc::MaterialId>(module, "MaterialId");
    bind_id<dcc::ImageId>(module, "ImageId");
    bind_id<dcc::ObjectId>(module, "ObjectId");

    nb::class_<dcc::Error>(module, "ValidationError")
        .def_ro("command_index", &dcc::Error::command_index)
        .def_ro("message", &dcc::Error::message);
    nb::class_<dcc::Vec3>(module, "Vec3")
        .def(nb::init<float, float, float>(), nb::arg("x") = 0.0F,
             nb::arg("y") = 0.0F, nb::arg("z") = 0.0F)
        .def_rw("x", &dcc::Vec3::x)
        .def_rw("y", &dcc::Vec3::y)
        .def_rw("z", &dcc::Vec3::z);
    nb::class_<dcc::Transform>(module, "Transform")
        .def(nb::init<>())
        .def_rw("translation", &dcc::Transform::translation)
        .def_rw("rotation", &dcc::Transform::rotation)
        .def_rw("scale", &dcc::Transform::scale);
    nb::class_<dcc::Mesh>(module, "Mesh")
        .def_ro("id", &dcc::Mesh::id)
        .def_ro("name", &dcc::Mesh::name)
        .def_prop_ro(
            "vertex_count",
            [](const dcc::Mesh &value) { return value.vertices.size(); })
        .def_prop_ro("index_count", [](const dcc::Mesh &value) {
            return value.indices.size();
        });
    nb::class_<dcc::Material>(module, "Material")
        .def_ro("id", &dcc::Material::id)
        .def_ro("name", &dcc::Material::name);
    nb::class_<dcc::Image>(module, "Image")
        .def_ro("id", &dcc::Image::id)
        .def_ro("name", &dcc::Image::name)
        .def_ro("width", &dcc::Image::width)
        .def_ro("height", &dcc::Image::height);
    nb::class_<dcc::Object>(module, "Object")
        .def_ro("id", &dcc::Object::id)
        .def_ro("name", &dcc::Object::name)
        .def_ro("mesh", &dcc::Object::mesh)
        .def_ro("material", &dcc::Object::material)
        .def_ro("transform", &dcc::Object::transform);

    nb::class_<PyTransaction>(module, "Transaction")
        .def(nb::init<>())
        .def_static("deserialize", &PyTransaction::decode)
        .def("serialize", &PyTransaction::encode)
        .def("__len__", &PyTransaction::size)
        .def("create_mesh", &PyTransaction::create_mesh)
        .def("create_cube", &PyTransaction::create_cube, nb::arg("id"),
             nb::arg("name") = "Cube")
        .def("create_material", &PyTransaction::create_material)
        .def("create_image", &PyTransaction::create_image)
        .def("write_image_region", &PyTransaction::write_image_region,
             nb::arg("id"), nb::arg("x"), nb::arg("y"), nb::arg("width"),
             nb::arg("height"), nb::arg("rgba"))
        .def("create_object", &PyTransaction::create_object, nb::arg("id"),
             nb::arg("name"), nb::arg("mesh") = nb::none(),
             nb::arg("material") = nb::none())
        .def("delete_mesh", &PyTransaction::delete_mesh)
        .def("delete_material", &PyTransaction::delete_material)
        .def("delete_image", &PyTransaction::delete_image)
        .def("delete_object", &PyTransaction::delete_object)
        .def("rename_object", &PyTransaction::rename_object)
        .def("set_object_mesh", &PyTransaction::set_object_mesh)
        .def("set_object_material", &PyTransaction::set_object_material)
        .def("set_object_transform", &PyTransaction::set_object_transform);
    nb::class_<PyScene>(module, "Scene")
        .def(nb::init<>())
        .def("allocate_mesh_id", &PyScene::allocate_mesh_id)
        .def("allocate_material_id", &PyScene::allocate_material_id)
        .def("allocate_image_id", &PyScene::allocate_image_id)
        .def("allocate_object_id", &PyScene::allocate_object_id)
        .def("validate", &PyScene::validate)
        .def("apply", &PyScene::apply)
        .def("canonical_state", &PyScene::canonical_state)
        .def_prop_ro("meshes", &PyScene::meshes)
        .def_prop_ro("materials", &PyScene::materials)
        .def_prop_ro("images", &PyScene::images)
        .def_prop_ro("objects", &PyScene::objects);
    nb::class_<PyHistory>(module, "History")
        .def(nb::init<>())
        .def(nb::init<const std::filesystem::path &>(), nb::arg("journal"))
        .def_static("recover", &PyHistory::recover, nb::arg("journal"))
        .def("allocate_mesh_id", &PyHistory::allocate_mesh_id)
        .def("allocate_material_id", &PyHistory::allocate_material_id)
        .def("allocate_image_id", &PyHistory::allocate_image_id)
        .def("allocate_object_id", &PyHistory::allocate_object_id)
        .def("commit", &PyHistory::commit)
        .def("undo", &PyHistory::undo)
        .def("redo", &PyHistory::redo)
        .def_prop_ro("undo_size", &PyHistory::undo_size)
        .def_prop_ro("redo_size", &PyHistory::redo_size)
        .def_prop_ro("objects", &PyHistory::objects)
        .def("canonical_state", &PyHistory::canonical_state);
}
