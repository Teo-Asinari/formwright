#pragma once

#include "dcc/tiled_image.hpp"
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace dcc {

enum class EntityKind : std::uint8_t { mesh, material, image, object };

template <EntityKind Kind> struct Id {
    std::uint64_t value{};
    auto operator<=>(const Id &) const = default;
    explicit operator bool() const noexcept { return value != 0; }
};
using MeshId = Id<EntityKind::mesh>;
using MaterialId = Id<EntityKind::material>;
using ImageId = Id<EntityKind::image>;
using ObjectId = Id<EntityKind::object>;

struct Vec3 {
    float x{}, y{}, z{};
    auto operator<=>(const Vec3 &) const = default;
};
struct Transform {
    Vec3 translation{};
    Vec3 rotation{}; // Euler radians, XYZ
    Vec3 scale{1.0F, 1.0F, 1.0F};
    auto operator<=>(const Transform &) const = default;
};
struct Vertex {
    Vec3 position{};
    Vec3 normal{};
    auto operator<=>(const Vertex &) const = default;
};
// Mesh owns its CPU vertex/index storage. Indices describe triangles.
struct Mesh {
    MeshId id;
    std::string name;
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    Mesh() = default;
    Mesh(MeshId value_id, std::string value_name,
         std::vector<Vertex> value_vertices = {},
         std::vector<std::uint32_t> value_indices = {})
        : id(value_id), name(std::move(value_name)),
          vertices(std::move(value_vertices)),
          indices(std::move(value_indices)) {}
};
struct Material {
    MaterialId id;
    std::string name;
};
struct Image {
    ImageId id;
    std::string name;
    std::uint32_t width{}, height{};
    std::optional<TiledRgbaImage> pixels{};
};
// Upper bounds on a transactional image, far above the 4K textures painting
// uses. A transaction is untrusted text -- a journal line, a CLI argument --
// and without them an 18-byte "create image" asked for gigabytes.
inline constexpr std::uint32_t kMaxImageDimension = 16384;
inline constexpr std::uint64_t kMaxImagePixels = 64ULL * 1024ULL * 1024ULL;
[[nodiscard]] constexpr bool
image_size_allowed(std::uint32_t width, std::uint32_t height) noexcept {
    return width != 0 && height != 0 && width <= kMaxImageDimension &&
           height <= kMaxImageDimension &&
           static_cast<std::uint64_t>(width) * height <= kMaxImagePixels;
}
struct Object {
    ObjectId id;
    std::string name;
    std::optional<MeshId> mesh;
    std::optional<MaterialId> material;
    Transform transform{};
};

struct CreateMesh {
    Mesh value;
};
struct CreateMaterial {
    Material value;
};
struct CreateImage {
    Image value;
};
struct CreateObject {
    Object value;
};
struct DeleteMesh {
    MeshId id;
};
struct DeleteMaterial {
    MaterialId id;
};
struct DeleteImage {
    ImageId id;
};
struct DeleteObject {
    ObjectId id;
};
struct RenameObject {
    ObjectId id;
    std::string name;
};
struct SetObjectMesh {
    ObjectId id;
    std::optional<MeshId> mesh;
};
struct SetObjectMaterial {
    ObjectId id;
    std::optional<MaterialId> material;
};
struct SetObjectTransform {
    ObjectId id;
    Transform transform;
};
struct WriteImageRegion {
    ImageId id;
    ImageRegion region;
    std::vector<std::uint8_t> rgba;
};

using Command =
    std::variant<CreateMesh, CreateMaterial, CreateImage, CreateObject,
                 DeleteMesh, DeleteMaterial, DeleteImage, DeleteObject,
                 RenameObject, SetObjectMesh, SetObjectMaterial,
                 SetObjectTransform, WriteImageRegion>;
struct Transaction {
    std::vector<Command> commands;
};

struct Error {
    std::size_t command_index{};
    std::string message;
};
using Result = std::optional<Error>;

class Scene {
  public:
    // IDs are process-independent values serialized inside create commands.
    template <class IdType> IdType allocate_id() { return IdType{next_id_++}; }
    // Validation simulates the complete transaction; apply is all-or-nothing.
    [[nodiscard]] Result validate(const Transaction &) const;
    [[nodiscard]] Result apply(const Transaction &);
    [[nodiscard]] const auto &meshes() const noexcept { return meshes_; }
    [[nodiscard]] const auto &materials() const noexcept { return materials_; }
    [[nodiscard]] const auto &images() const noexcept { return images_; }
    [[nodiscard]] const auto &objects() const noexcept { return objects_; }
    [[nodiscard]] std::string canonical_state() const;

  private:
    friend class History;
    [[nodiscard]] Result apply_one(const Command &, Command *inverse);
    std::uint64_t next_id_{1};
    std::map<MeshId, Mesh> meshes_;
    std::map<MaterialId, Material> materials_;
    std::map<ImageId, Image> images_;
    std::map<ObjectId, Object> objects_;
};

class Journal {
  public:
    explicit Journal(std::filesystem::path path) : path_(std::move(path)) {}
    // Journal I/O is serialized across processes by a persistent `.lock`
    // sidecar. Appending directly protects record bytes only; use a journal-
    // backed History when validation against the latest scene also matters.
    // Appends one canonical checksummed record and requests durable storage.
    void append(const Transaction &);
    // Returns the valid prefix; a corrupt/truncated tail is never interpreted.
    [[nodiscard]] std::vector<Transaction> recover() const;
    // Incremental tail read for followers. Returns the complete,
    // checksum-valid records that start at byte `offset` and advances `offset`
    // past the last record it fully consumed. A torn or corrupt tail is
    // ignored and leaves the offset in front of it, so a record finished by a
    // later append is still picked up on the next call.
    [[nodiscard]] std::vector<Transaction> follow(std::uint64_t &offset) const;
    [[nodiscard]] const std::filesystem::path &path() const { return path_; }

  private:
    std::filesystem::path path_;
};

class History {
  public:
    explicit History(Scene scene = {}, std::optional<Journal> journal = {});
    [[nodiscard]] Result commit(const Transaction &);
    // Applies a transaction that is ALREADY durable in the journal: validates,
    // applies, and records the inverse for undo, but never appends. This is
    // what a follower uses for records another process wrote.
    [[nodiscard]] Result adopt(const Transaction &);
    [[nodiscard]] Result undo();
    [[nodiscard]] Result redo();
    [[nodiscard]] const Scene &scene() const noexcept { return scene_; }
    [[nodiscard]] Scene &scene() noexcept { return scene_; }
    [[nodiscard]] std::size_t undo_size() const noexcept {
        return undo_.size();
    }
    [[nodiscard]] std::size_t redo_size() const noexcept {
        return redo_.size();
    }
    // Makes the current scene the point undo cannot go behind, as recover()
    // does for a replayed journal. What is already durable stays durable; only
    // the interactive undo and redo stacks are dropped.
    void mark_baseline() noexcept {
        undo_.clear();
        redo_.clear();
    }
    // Replays durable state. Interactive undo history intentionally starts
    // new.
    static History recover(const Journal &);

  private:
    [[nodiscard]] Result prepare(const Transaction &, Scene &candidate,
                                 Transaction &inverse) const;
    // Caller holds the journal's interprocess lock. Pulls in records another
    // writer committed before this operation validates its own transaction.
    void refresh_journal_locked();
    Scene scene_;
    std::optional<Journal> journal_;
    std::uint64_t journal_size_{};
    std::vector<Transaction> undo_;
    std::vector<Transaction> redo_;
};

[[nodiscard]] std::string serialize(const Transaction &);
[[nodiscard]] Transaction deserialize(std::string_view);
[[nodiscard]] Mesh make_cube_mesh(MeshId, std::string name = "Cube");

} // namespace dcc
