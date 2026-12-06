#pragma once

#include "dcc/core.hpp"
#include "dcc/preview_io.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <system_error>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace dcc {

// Binds a display-only PreviewScene to the transactional core, and follows a
// journal so a second process can drive the running viewport.
//
// What the transactional scene owns is object IDENTITY only: a name, a
// transform, and the fact that the object exists. Geometry is deliberately NOT
// mirrored. A production .andmesh is hundreds of megabytes of positions and
// normals that already live in the viewport's GPU buffers; copying it into
// dcc::Mesh would double that for no gain, so every object is created with
// mesh = std::nullopt (which CreateObject accepts -- it only resolves a mesh
// reference when one is actually given) and the preview draws stay the sole
// owner of the vertices.
//
// The viewport is primarily a follower and drains before local edits for
// prompt display updates. Correctness does not depend on that timing:
// journal-backed History operations take an interprocess lock across their own
// refresh, validation and durable append, so a record arriving after this
// bridge's poll is still incorporated before the local transaction validates.
class SceneBridge {
  public:
    struct Update {
        std::size_t transactions{}; // records adopted from other writers
        std::size_t commands{};
        std::size_t
            rejected{};      // records that did not validate against our state
        std::string summary; // short human-readable note for the HUD
        [[nodiscard]] bool any() const noexcept {
            return transactions != 0 || rejected != 0;
        }
    };

    // Mirrors every preview object into the transactional scene. When
    // journal_path names an existing non-empty journal the durable state is
    // recovered first; when `initial_scene` is set, that scene is used
    // instead. Current preview/project snapshots bind by persistent ID first,
    // then unclaimed objects by name. Legacy snapshots have no IDs and bind by
    // name only. Unbound preview objects are ingested so the same IDs are
    // visible to `formwright_cli --journal <path> --request
    // '{"version":1,"method":"scene.get"}'`.
    void attach(const PreviewScene &preview,
                const std::filesystem::path &journal_path,
                const Scene *initial_scene = nullptr) {
        ids_.assign(preview.objects.size(), ObjectId{});
        journal_path_ = journal_path;
        std::optional<Journal> journal;
        if (!journal_path_.empty())
            journal.emplace(journal_path_);
        if (journal && journal_bytes() > 0) {
            history_ = History::recover(*journal);
            bind_by_name(preview, creation_names(*journal));
        } else if (initial_scene != nullptr) {
            history_ = History{*initial_scene, journal};
            bind_by_name(preview);
        } else {
            history_ = History{Scene{}, journal};
        }
        ingest_unbound(preview);
        resync_offset();
        attached_ = true;
    }

    [[nodiscard]] bool attached() const noexcept { return attached_; }
    [[nodiscard]] bool has_journal() const noexcept {
        return !journal_path_.empty();
    }
    [[nodiscard]] const std::filesystem::path &journal_path() const noexcept {
        return journal_path_;
    }
    [[nodiscard]] History &history() noexcept { return history_; }
    [[nodiscard]] const History &history() const noexcept { return history_; }
    // Preview index -> transactional ID. A zero ID means the preview object
    // could not be bound (an ingest that failed validation, say).
    [[nodiscard]] const std::vector<ObjectId> &ids() const noexcept {
        return ids_;
    }
    [[nodiscard]] ObjectId id_at(std::size_t preview_index) const {
        return preview_index < ids_.size() ? ids_[preview_index] : ObjectId{};
    }
    [[nodiscard]] std::optional<std::size_t> index_of(ObjectId id) const {
        const auto found = index_.find(id.value);
        return found == index_.end() ? std::optional<std::size_t>{}
                                     : found->second;
    }
    [[nodiscard]] const std::string &last_error() const noexcept {
        return last_error_;
    }

    // Locally authored edit: drains other writers first, then appends.
    [[nodiscard]] bool commit(const Transaction &transaction) {
        if (!attached_)
            return false;
        (void)poll(true);
        // Journal::append throws when the file cannot be made durable. An
        // interactive session must survive that with a note, not an abort.
        try {
            if (const auto error = history_.commit(transaction)) {
                last_error_ = error->message;
                return false;
            }
        } catch (const std::exception &failure) {
            last_error_ = failure.what();
            return false;
        }
        last_error_.clear();
        resync_offset();
        return true;
    }
    // An object the viewport authored after attach, rather than one that came
    // from the file. ingest_unbound covers the latter and runs once; this is
    // the former, and without it a viewport-side add was display-only: no ID,
    // so no undo, nothing in the journal, and nothing an agent tailing it
    // could see -- which also meant the object could never be deleted
    // transactionally, because delete needs the ID this hands back.
    //
    // `preview_index` is the slot the caller has just appended to its own
    // PreviewScene, so ids_ grows to match. Returns the new ID, or nullopt
    // when the commit was rejected, in which case nothing was bound.
    [[nodiscard]] std::optional<ObjectId>
    create_object(std::size_t preview_index, const std::string &name,
                  Transform transform = {}) {
        if (!attached_)
            return std::nullopt;
        const auto id = fresh_id();
        // Identity only, exactly as ingest does: geometry stays display-side
        // so a large scene is never duplicated into the transactional
        // document. The pose is the one the viewport is already showing, so a
        // split piece does not snap back to the origin the next time the
        // journal is reapplied.
        Transaction create;
        create.commands.emplace_back(
            CreateObject{Object{id, name.empty() ? "Object" : name,
                                std::nullopt, std::nullopt, transform}});
        if (!commit(create))
            return std::nullopt;
        if (preview_index >= ids_.size())
            ids_.resize(preview_index + 1, ObjectId{});
        remember(preview_index, id);
        return id;
    }

    [[nodiscard]] bool undo() { return step(true); }
    [[nodiscard]] bool redo() { return step(false); }

    // Adopts records other processes appended since the last poll. Throttled
    // to one filesystem probe every ~200 ms; `force` bypasses the throttle.
    [[nodiscard]] Update poll(bool force = false) {
        Update update;
        if (!attached_ || journal_path_.empty())
            return update;
        const auto now = std::chrono::steady_clock::now();
        if (!force && now - last_poll_ < std::chrono::milliseconds(200))
            return update;
        last_poll_ = now;
        const auto size = journal_bytes();
        if (size <= follow_offset_) {
            // A journal that shrank was replaced underneath us; restart the
            // tail rather than reading from a stale offset.
            if (size < follow_offset_)
                follow_offset_ = size;
            return update;
        }
        const Journal journal{journal_path_};
        for (const auto &record : journal.follow(follow_offset_)) {
            if (const auto error = history_.adopt(record)) {
                ++update.rejected;
                last_error_ = error->message;
                continue;
            }
            ++update.transactions;
            update.commands += record.commands.size();
            update.summary = describe(record);
        }
        if (update.rejected != 0 && update.summary.empty())
            update.summary = "rejected: " + last_error_;
        return update;
    }

  private:
    [[nodiscard]] std::uint64_t journal_bytes() const {
        if (journal_path_.empty())
            return 0;
        std::error_code code;
        const auto size = std::filesystem::file_size(journal_path_, code);
        return code ? 0U : static_cast<std::uint64_t>(size);
    }
    void resync_offset() { follow_offset_ = journal_bytes(); }
    // An ID no preview object is bound to. The scene's allocator only knows
    // the objects it holds, but a project keeps its deleted objects (hidden,
    // with their persistent IDs) while its saved scene has dropped them --
    // so when the newest object had been deleted, the allocator handed its
    // ID to the next object added, and the deleted one came back under the
    // new object's name and pose.
    [[nodiscard]] ObjectId fresh_id() {
        auto id = history_.scene().allocate_id<ObjectId>();
        while (index_.contains(id.value))
            id = history_.scene().allocate_id<ObjectId>();
        return id;
    }
    void remember(std::size_t preview_index, ObjectId id) {
        ids_[preview_index] = id;
        index_[id.value] = preview_index;
    }
    [[nodiscard]] bool step(bool backwards) {
        if (!attached_)
            return false;
        (void)poll(true);
        try {
            if (const auto error =
                    backwards ? history_.undo() : history_.redo()) {
                last_error_ = error->message;
                return false;
            }
        } catch (const std::exception &failure) {
            last_error_ = failure.what();
            return false;
        }
        last_error_.clear();
        resync_offset();
        return true;
    }
    [[nodiscard]] static std::string display_name(const PreviewScene &preview,
                                                  std::size_t i) {
        const auto &name = preview.objects[i].name;
        return name.empty() ? "Object" + std::to_string(i) : name;
    }
    // Each object's name when the journal created it, in creation order. The
    // ingest that first attached this scene created every file object under
    // its file name, so this still names them after a rename -- which the
    // object's current name does not.
    [[nodiscard]] static std::vector<std::pair<std::string, ObjectId>>
    creation_names(const Journal &journal) {
        std::vector<std::pair<std::string, ObjectId>> created;
        for (const auto &record : journal.recover())
            for (const auto &command : record.commands)
                if (const auto *create = std::get_if<CreateObject>(&command))
                    created.emplace_back(create->value.name, create->value.id);
        return created;
    }
    // Pairs each preview object with a transactional one: by the persistent ID
    // a project stored, then by the name the object was created under, then
    // by its current name. Creation name comes before current name so that a
    // rename made while the viewport was closed -- two objects swapping names,
    // even -- still binds each object to itself instead of to a stranger or to
    // nothing, which re-ingested it as a duplicate.
    void bind_by_name(
        const PreviewScene &preview,
        const std::vector<std::pair<std::string, ObjectId>> &created = {}) {
        std::unordered_set<std::uint64_t> claimed;
        for (std::size_t i = 0; i < preview.objects.size(); ++i) {
            const ObjectId id{preview.objects[i].persistent_id};
            if (id) {
                remember(i, id);
                claimed.insert(id.value);
            }
        }
        const auto &objects = history_.scene().objects();
        const auto bind_from =
            [&](std::unordered_map<std::string, std::vector<ObjectId>>
                    by_name) {
                std::unordered_map<std::string, std::size_t> taken;
                for (std::size_t i = 0; i < preview.objects.size(); ++i) {
                    if (ids_[i])
                        continue;
                    const auto name = display_name(preview, i);
                    const auto bucket = by_name.find(name);
                    if (bucket == by_name.end())
                        continue;
                    auto &used = taken[name];
                    while (used < bucket->second.size() &&
                           claimed.contains(bucket->second[used].value))
                        ++used;
                    if (used >= bucket->second.size())
                        continue;
                    remember(i, bucket->second[used]);
                    claimed.insert(bucket->second[used].value);
                    ++used;
                }
            };
        std::unordered_map<std::string, std::vector<ObjectId>> by_created;
        for (const auto &[name, id] : created)
            if (objects.contains(id) && !claimed.contains(id.value))
                by_created[name].push_back(id);
        bind_from(std::move(by_created));
        // std::map iterates in ID order, so each bucket is already
        // deterministic; consuming from the front pairs duplicate names in a
        // stable order.
        std::unordered_map<std::string, std::vector<ObjectId>> by_name;
        for (const auto &[id, object] : objects)
            if (!claimed.contains(id.value))
                by_name[object.name].push_back(id);
        bind_from(std::move(by_name));
    }
    void ingest_unbound(const PreviewScene &preview) {
        Transaction ingest;
        std::vector<std::pair<std::size_t, ObjectId>> pending;
        for (std::size_t i = 0; i < preview.objects.size(); ++i) {
            if (ids_[i])
                continue;
            const auto id = fresh_id();
            // Identity transform, no mesh, no material: identity only.
            ingest.commands.emplace_back(
                CreateObject{Object{id,
                                    display_name(preview, i),
                                    std::nullopt,
                                    std::nullopt,
                                    {}}});
            pending.emplace_back(i, id);
        }
        if (ingest.commands.empty())
            return;
        if (const auto error = history_.commit(ingest)) {
            last_error_ = error->message;
            return;
        }
        // The ingest is journalled so other processes see the same IDs, but it
        // is not an edit: undoing it deleted every object the file brought in,
        // which is what Ctrl+Z did once the user's own edits ran out.
        history_.mark_baseline();
        for (const auto &[i, id] : pending)
            remember(i, id);
    }
    [[nodiscard]] std::string describe(const Transaction &record) const {
        if (record.commands.empty())
            return "empty transaction";
        std::string text;
        std::visit(
            [&](const auto &command) {
                using T = std::decay_t<decltype(command)>;
                if constexpr (std::is_same_v<T, RenameObject>)
                    text = "renamed to " + command.name;
                else if constexpr (std::is_same_v<T, SetObjectTransform>)
                    text = "moved " + label(command.id);
                else if constexpr (std::is_same_v<T, CreateObject>)
                    text = "created " + command.value.name;
                else if constexpr (std::is_same_v<T, DeleteObject>)
                    text = "deleted " + label(command.id);
                else
                    text = "scene edit";
            },
            record.commands.back());
        if (record.commands.size() > 1)
            text += " (+" + std::to_string(record.commands.size() - 1) + ")";
        return text;
    }
    [[nodiscard]] std::string label(ObjectId id) const {
        const auto &objects = history_.scene().objects();
        const auto found = objects.find(id);
        return found == objects.end() ? ("#" + std::to_string(id.value))
                                      : found->second.name;
    }

    History history_{};
    std::filesystem::path journal_path_;
    std::vector<ObjectId> ids_;
    std::map<std::uint64_t, std::size_t> index_;
    std::uint64_t follow_offset_ = 0;
    std::chrono::steady_clock::time_point last_poll_{};
    std::string last_error_;
    bool attached_ = false;
};

} // namespace dcc
