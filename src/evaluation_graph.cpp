#include "dcc/evaluation_graph.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace dcc {
namespace {

class Hash {
  public:
    Hash() = default;
    explicit Hash(std::uint64_t value) noexcept : value_(value) {}
    void bytes(const void *data, std::size_t size) noexcept {
        const auto *p = static_cast<const std::uint8_t *>(data);
        for (std::size_t i = 0; i < size; ++i) {
            value_ ^= p[i];
            value_ *= 1099511628211ULL;
        }
    }
    template <class T> void value(const T &v) noexcept {
        bytes(&v, sizeof(v));
    }
    void text(const std::string &s) noexcept {
        bytes(s.data(), s.size());
        value(static_cast<std::uint64_t>(s.size()));
    }
    [[nodiscard]] std::uint64_t get() const noexcept { return value_; }

  private:
    std::uint64_t value_{1469598103934665603ULL};
};

// Eight bytes a step: mesh arrays run to hundreds of megabytes, and the
// byte-wise hash over Scene::canonical_state's text form cost 1.7 s on a
// 7M-triangle scene -- on every shading, exposure or light change.
void hash_words(Hash &h, const void *data, std::size_t size) noexcept {
    const auto *p = static_cast<const std::uint8_t *>(data);
    std::uint64_t acc = h.get();
    std::size_t i = 0;
    for (; i + 8 <= size; i += 8) {
        std::uint64_t word{};
        std::memcpy(&word, p + i, 8);
        acc = (acc ^ word) * 0x9E3779B97F4A7C15ULL;
        acc ^= acc >> 29U;
    }
    h = Hash(acc);
    h.bytes(p + i, size - i);
    h.value(static_cast<std::uint64_t>(size));
}

// Everything canonical_state writes, hashed from the values themselves.
std::uint64_t scene_hash(const Scene &scene,
                         std::uint64_t render_hash) noexcept {
    Hash h;
    for (const auto &[id, mesh] : scene.meshes()) {
        h.value(id.value);
        h.text(mesh.name);
        hash_words(h, mesh.vertices.data(),
                   mesh.vertices.size() * sizeof(Vertex));
        hash_words(h, mesh.indices.data(),
                   mesh.indices.size() * sizeof(std::uint32_t));
    }
    for (const auto &[id, material] : scene.materials()) {
        h.value(id.value);
        h.text(material.name);
    }
    for (const auto &[id, image] : scene.images()) {
        h.value(id.value);
        h.value(image.width);
        h.value(image.height);
        h.text(image.name);
    }
    for (const auto &[id, object] : scene.objects()) {
        h.value(id.value);
        h.value(object.mesh ? object.mesh->value + 1 : 0);
        h.value(object.material ? object.material->value + 1 : 0);
        h.text(object.name);
        for (const auto v :
             {object.transform.translation, object.transform.rotation,
              object.transform.scale}) {
            h.value(std::bit_cast<std::uint32_t>(v.x));
            h.value(std::bit_cast<std::uint32_t>(v.y));
            h.value(std::bit_cast<std::uint32_t>(v.z));
        }
    }
    h.value(render_hash);
    return h.get();
}

std::uint64_t mesh_hash(const Mesh *mesh) noexcept {
    if (mesh == nullptr)
        return 0;
    Hash h;
    h.value(mesh->id.value);
    h.text(mesh->name);
    for (const auto &v : mesh->vertices) {
        h.value(std::bit_cast<std::uint32_t>(v.position.x));
        h.value(std::bit_cast<std::uint32_t>(v.position.y));
        h.value(std::bit_cast<std::uint32_t>(v.position.z));
        h.value(std::bit_cast<std::uint32_t>(v.normal.x));
        h.value(std::bit_cast<std::uint32_t>(v.normal.y));
        h.value(std::bit_cast<std::uint32_t>(v.normal.z));
    }
    for (const auto i : mesh->indices)
        h.value(i);
    return h.get();
}

std::uint64_t material_hash(const Material *material) noexcept {
    if (material == nullptr)
        return 0;
    Hash h;
    h.value(material->id.value);
    h.text(material->name);
    return h.get();
}

EvaluationStamp make_stamp(const Scene &scene, ObjectId id) noexcept {
    EvaluationStamp result;
    result.object = id;
    const auto object = scene.objects().find(id);
    if (object == scene.objects().end())
        return result;
    const auto &value = object->second;
    Hash h;
    h.value(value.id.value);
    h.text(value.name);
    h.value(std::bit_cast<std::uint32_t>(value.transform.translation.x));
    h.value(std::bit_cast<std::uint32_t>(value.transform.translation.y));
    h.value(std::bit_cast<std::uint32_t>(value.transform.translation.z));
    h.value(std::bit_cast<std::uint32_t>(value.transform.rotation.x));
    h.value(std::bit_cast<std::uint32_t>(value.transform.rotation.y));
    h.value(std::bit_cast<std::uint32_t>(value.transform.rotation.z));
    h.value(std::bit_cast<std::uint32_t>(value.transform.scale.x));
    h.value(std::bit_cast<std::uint32_t>(value.transform.scale.y));
    h.value(std::bit_cast<std::uint32_t>(value.transform.scale.z));
    if (value.mesh)
        h.value(value.mesh->value);
    if (value.material)
        h.value(value.material->value);
    result.object_hash = h.get();
    result.mesh_hash =
        value.mesh ? mesh_hash(scene.meshes().find(*value.mesh) ==
                                       scene.meshes().end()
                                   ? nullptr
                                   : &scene.meshes().find(*value.mesh)->second)
                   : 0;
    result.material_hash =
        value.material
            ? material_hash(
                  scene.materials().find(*value.material) ==
                          scene.materials().end()
                      ? nullptr
                      : &scene.materials().find(*value.material)->second)
            : 0;
    return result;
}

// Object IDs de-duplicated in input order, each stamped against one scene.
std::vector<EvaluationStamp>
capture_stamps(const Scene &scene, const std::vector<ObjectId> &objects) {
    std::vector<ObjectId> unique;
    unique.reserve(objects.size());
    for (const auto id : objects)
        if (std::find(unique.begin(), unique.end(), id) == unique.end())
            unique.push_back(id);
    std::vector<EvaluationStamp> stamps;
    stamps.reserve(unique.size());
    for (const auto id : unique)
        stamps.push_back(make_stamp(scene, id));
    return stamps;
}

// Objects whose stamp differs between two scenes, including ones present in
// only one of them.
std::vector<ObjectId> invalidated_between(const Scene &prior,
                                          const Scene &next) {
    std::vector<ObjectId> result;
    for (const auto &[id, ignored] : prior.objects())
        if (!next.objects().contains(id) ||
            make_stamp(prior, id) != make_stamp(next, id))
            result.push_back(id);
    for (const auto &[id, ignored] : next.objects())
        if (!prior.objects().contains(id))
            result.push_back(id);
    return result;
}

} // namespace

EvaluationGraph::EvaluationGraph() : state_(std::make_shared<State>()) {
    state_->current = std::make_shared<const SceneSnapshot>();
}

void EvaluationJob::cancel() noexcept {
    if (cancelled_)
        cancelled_->store(true, std::memory_order_release);
}

bool EvaluationJob::cancelled() const noexcept {
    return cancelled_ && cancelled_->load(std::memory_order_acquire);
}

void EvaluationJob::wait() {
    if (work_.valid())
        work_.get();
}

std::uint64_t EvaluationGraph::publish(const Scene &scene,
                                       std::uint64_t render_hash) {
    const auto content_hash = scene_hash(scene, render_hash);
    std::lock_guard lock(state_->mutex);
    if (state_->current && state_->current->content_hash == content_hash &&
        state_->current->render_hash == render_hash)
        return state_->current->revision;
    auto next = std::make_shared<SceneSnapshot>();
    next->scene = scene;
    next->revision = state_->current ? state_->current->revision + 1 : 1;
    next->content_hash = content_hash;
    next->render_hash = render_hash;
    state_->current = std::move(next);
    return state_->current->revision;
}

std::shared_ptr<const SceneSnapshot>
EvaluationGraph::snapshot() const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->current;
}
bool EvaluationGraph::is_current(const SceneSnapshot &value) const noexcept {
    std::lock_guard lock(state_->mutex);
    return state_->current.get() == &value;
}
bool EvaluationGraph::commit_if_current(const SceneSnapshot &value,
                                        std::function<void()> callback) const {
    if (!callback)
        throw std::invalid_argument("evaluation callback is empty");
    std::lock_guard lock(state_->mutex);
    if (state_->current.get() != &value)
        return false;
    callback();
    return true;
}
EvaluationStamp EvaluationGraph::stamp(ObjectId object) const noexcept {
    std::lock_guard lock(state_->mutex);
    return make_stamp(state_->current->scene, object);
}
bool EvaluationGraph::valid(const EvaluationStamp &value) const noexcept {
    std::lock_guard lock(state_->mutex);
    return value == make_stamp(state_->current->scene, value.object);
}

EvaluationJob EvaluationGraph::schedule(
    ObjectId object,
    std::function<void(const SceneSnapshot &, EvaluationStamp)> callback)
    const {
    if (!callback)
        throw std::invalid_argument("evaluation callback is empty");
    const auto snapshot = this->snapshot();
    const auto captured_stamp = make_stamp(snapshot->scene, object);
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    auto work = std::async(std::launch::async, [snapshot, captured_stamp,
                                                callback = std::move(callback),
                                                cancelled]() mutable {
        if (!cancelled->load(std::memory_order_acquire))
            callback(*snapshot, captured_stamp);
    });
    return EvaluationJob{std::move(cancelled), std::move(work)};
}

EvaluationJob EvaluationGraph::schedule_latest(
    ObjectId object,
    std::function<void(const SceneSnapshot &, EvaluationStamp)> callback)
    const {
    if (!callback)
        throw std::invalid_argument("evaluation callback is empty");
    const auto state = state_;
    const auto snapshot = this->snapshot();
    const auto captured_stamp = make_stamp(snapshot->scene, object);
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    auto work =
        std::async(std::launch::async,
                   [state, snapshot, captured_stamp,
                    callback = std::move(callback), cancelled]() mutable {
                       if (cancelled->load(std::memory_order_acquire))
                           return;
                       std::unique_lock lock(state->mutex);
                       if (cancelled->load(std::memory_order_acquire) ||
                           state->current.get() != snapshot.get())
                           return;
                       callback(*snapshot, captured_stamp);
                   });
    return EvaluationJob{std::move(cancelled), std::move(work)};
}

EvaluationJob EvaluationGraph::schedule_many(
    const std::vector<ObjectId> &objects,
    std::function<void(const SceneSnapshot &,
                       const std::vector<EvaluationStamp> &)>
        callback) const {
    if (!callback)
        throw std::invalid_argument("evaluation callback is empty");
    const auto snapshot = this->snapshot();
    auto stamps = capture_stamps(snapshot->scene, objects);
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    auto work =
        std::async(std::launch::async,
                   [snapshot, stamps = std::move(stamps),
                    callback = std::move(callback), cancelled]() mutable {
                       if (!cancelled->load(std::memory_order_acquire))
                           callback(*snapshot, stamps);
                   });
    return EvaluationJob{std::move(cancelled), std::move(work)};
}

EvaluationJob EvaluationGraph::schedule_cancellable(
    const std::vector<ObjectId> &objects,
    std::function<void(const SceneSnapshot &,
                       const std::vector<EvaluationStamp> &,
                       const std::atomic_bool &)>
        callback) const {
    if (!callback)
        throw std::invalid_argument("evaluation callback is empty");
    const auto snapshot = this->snapshot();
    auto stamps = capture_stamps(snapshot->scene, objects);
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    auto work =
        std::async(std::launch::async,
                   [snapshot, stamps = std::move(stamps),
                    callback = std::move(callback), cancelled]() mutable {
                       // A job cancelled before its thread ran still does no
                       // work at all; after that the callback decides how
                       // often to look at the flag.
                       if (!cancelled->load(std::memory_order_acquire))
                           callback(*snapshot, stamps, *cancelled);
                   });
    return EvaluationJob{std::move(cancelled), std::move(work)};
}

std::vector<ObjectId>
EvaluationGraph::invalidated_since(const SceneSnapshot &prior) const {
    const auto current = snapshot();
    return invalidated_between(prior.scene, current->scene);
}

EvaluationCursor::Delta
EvaluationCursor::advance(const EvaluationGraph &graph) {
    Delta delta;
    auto next = graph.snapshot();
    const auto prior = std::exchange(pinned_, next);
    delta.revision = next ? next->revision : 0;
    if (!prior) {
        delta.first = true;
        return delta;
    }
    // Identity, not revision: a revision number means nothing across two
    // graphs, and a consumer that re-attaches must not mistake a new graph's
    // first revision for the one it last saw.
    if (!next || prior.get() == next.get())
        return delta;
    delta.invalidated = invalidated_between(prior->scene, next->scene);
    const auto &before = prior->scene.objects();
    const auto &after = next->scene.objects();
    for (const auto id : delta.invalidated) {
        const auto was = before.find(id);
        const auto is = after.find(id);
        if ((was == before.end()) != (is == after.end())) {
            delta.membership_changed = true;
        } else if (was != before.end() &&
                   !(was->second.transform == is->second.transform)) {
            delta.transforms_changed = true;
        }
    }
    return delta;
}

} // namespace dcc
