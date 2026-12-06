#pragma once

#include "dcc/core.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace dcc {

// A render job owns one of these snapshots for its whole lifetime.  Scene is
// copied when published, so an interactive edit cannot change geometry while
// a worker is evaluating it.
struct SceneSnapshot {
    Scene scene;
    std::uint64_t revision{};
    std::uint64_t content_hash{};
    // Hash of display-side render dependencies (preview geometry and
    // settings). Zero is the headless/core-only contract.
    std::uint64_t render_hash{};
};

struct EvaluationStamp {
    ObjectId object{};
    std::uint64_t object_hash{};
    std::uint64_t mesh_hash{};
    std::uint64_t material_hash{};
    friend bool operator==(const EvaluationStamp &,
                           const EvaluationStamp &) = default;
};

class EvaluationJob {
  public:
    EvaluationJob() = default;
    EvaluationJob(EvaluationJob &&) noexcept = default;
    EvaluationJob &operator=(EvaluationJob &&) noexcept = default;
    EvaluationJob(const EvaluationJob &) = delete;
    EvaluationJob &operator=(const EvaluationJob &) = delete;

    // Requests cancellation. A callback that has already started is allowed to
    // finish; callbacks that have not started are skipped.
    void cancel() noexcept;
    [[nodiscard]] bool cancelled() const noexcept;
    void wait();

  private:
    friend class EvaluationGraph;
    EvaluationJob(std::shared_ptr<std::atomic_bool> cancelled,
                  std::future<void> work)
        : cancelled_(std::move(cancelled)), work_(std::move(work)) {}
    std::shared_ptr<std::atomic_bool> cancelled_;
    std::future<void> work_;
};

class EvaluationGraph {
  public:
    EvaluationGraph();

    // Publishing is cheap when the scene is unchanged: existing immutable
    // snapshots remain usable and no evaluation work is invalidated.
    std::uint64_t publish(const Scene &scene, std::uint64_t render_hash = 0);
    [[nodiscard]] std::shared_ptr<const SceneSnapshot>
    snapshot() const noexcept;
    [[nodiscard]] bool is_current(const SceneSnapshot &) const noexcept;
    // Commits a revision-tagged cache update only if the snapshot is current.
    // The callback runs under the same gate as schedule_latest and must not
    // re-enter this graph.
    [[nodiscard]] bool commit_if_current(const SceneSnapshot &,
                                         std::function<void()> callback) const;
    [[nodiscard]] EvaluationStamp stamp(ObjectId object) const noexcept;
    [[nodiscard]] bool valid(const EvaluationStamp &stamp) const noexcept;
    // Schedules a callback against a stable snapshot. The callback receives
    // the stamp captured with that snapshot, so publishing later edits cannot
    // alter the inputs of an in-flight evaluation.
    [[nodiscard]] EvaluationJob
    schedule(ObjectId object,
             std::function<void(const SceneSnapshot &, EvaluationStamp)>
                 callback) const;
    // Schedules work that may publish into the current render cache. The
    // callback runs while the graph's revision gate is held and is skipped if
    // its snapshot is no longer current. A callback must not publish a scene.
    [[nodiscard]] EvaluationJob
    schedule_latest(ObjectId object,
                    std::function<void(const SceneSnapshot &, EvaluationStamp)>
                        callback) const;
    // Schedules one batch against a stable snapshot. Object IDs are
    // de-duplicated in input order, which lets a renderer evaluate a
    // dependency set with one snapshot capture and one cancellation handle.
    [[nodiscard]] EvaluationJob
    schedule_many(const std::vector<ObjectId> &objects,
                  std::function<void(const SceneSnapshot &,
                                     const std::vector<EvaluationStamp> &)>
                      callback) const;
    // Like schedule_many, but the callback also receives the flag the returned
    // job's cancel() sets. The others check that flag once, before the
    // callback starts, which is no use to an evaluation that runs for seconds;
    // a callback given the flag can poll it and abandon its own work. The flag
    // outlives the callback because the job and the worker both hold it.
    [[nodiscard]] EvaluationJob schedule_cancellable(
        const std::vector<ObjectId> &objects,
        std::function<void(const SceneSnapshot &,
                           const std::vector<EvaluationStamp> &,
                           const std::atomic_bool &)> callback) const;
    // Objects whose own data or referenced mesh/material changed since the
    // supplied snapshot. Missing objects are included so caches can evict
    // them.
    [[nodiscard]] std::vector<ObjectId>
    invalidated_since(const SceneSnapshot &prior) const;

  private:
    struct State {
        mutable std::mutex mutex;
        std::shared_ptr<const SceneSnapshot> current;
    };
    std::shared_ptr<State> state_;
};

// One consumer's position in the graph's history.
//
// A cache holds the snapshot it last drew from and asks, once per frame, what
// changed against it, so the answer decides what is recomputed instead of a
// dirty flag set by whichever code path remembered to set it. The delta is
// computed between the two pinned snapshots, never against whatever the graph
// holds by then, so a publish racing advance() cannot skew it. A cursor
// belongs to one consumer and is not shared between threads.
class EvaluationCursor {
  public:
    struct Delta {
        std::uint64_t revision{}; // revision of the newly pinned snapshot
        std::vector<ObjectId> invalidated; // objects whose evaluation changed
        bool transforms_changed{}; // at least one invalidated object moved
        bool membership_changed{}; // an object appeared or disappeared
        bool first{};              // nothing had been pinned before
        // True when a consumer has to do anything at all.
        [[nodiscard]] bool any() const noexcept {
            return first || !invalidated.empty();
        }
        // What a shadow map or any other pose-dependent cache cares about. A
        // rename invalidates the object without moving it, and must not cost a
        // re-render.
        [[nodiscard]] bool poses_changed() const noexcept {
            return first || transforms_changed || membership_changed;
        }
    };

    // Pins the graph's current snapshot and reports what changed since the
    // previous pin.
    Delta advance(const EvaluationGraph &graph);
    [[nodiscard]] std::shared_ptr<const SceneSnapshot>
    pinned() const noexcept {
        return pinned_;
    }
    // Drops the pin, so the next advance() reports a first frame. For a
    // consumer that throws its caches away for a reason the graph cannot see.
    void reset() noexcept { pinned_.reset(); }

  private:
    std::shared_ptr<const SceneSnapshot> pinned_;
};

} // namespace dcc
