#include "dcc/evaluation_graph.hpp"

#include <atomic>
#include <cassert>
#include <future>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace dcc;

namespace {

Scene scene_with_cube(const char *name) {
    Scene scene;
    const auto mesh = scene.allocate_id<MeshId>();
    const auto object = scene.allocate_id<ObjectId>();
    const auto error = scene.apply({{CreateMesh{make_cube_mesh(mesh)},
                                     CreateObject{{object, name, mesh, {}}}}});
    assert(!error);
    return scene;
}

// A pre-start check is not cancellation for anything that runs longer than a
// frame, so schedule_cancellable hands the flag to the callback. This is the
// deterministic half: the job is already running when cancel() lands, and the
// callback has to see it.
void a_running_callback_observes_its_own_cancellation() {
    EvaluationGraph graph;
    auto scene = scene_with_cube("Cube");
    static_cast<void>(graph.publish(scene));

    std::promise<void> started;
    auto started_future = started.get_future();
    std::promise<void> release;
    auto ready = release.get_future().share();
    std::atomic_bool observed{false};
    std::atomic_bool ran{false};

    std::vector<ObjectId> objects;
    for (const auto &[id, ignored] : scene.objects())
        objects.push_back(id);
    auto job = graph.schedule_cancellable(
        objects,
        [&](const SceneSnapshot &, const std::vector<EvaluationStamp> &,
            const std::atomic_bool &cancelled) {
            ran.store(true);
            started.set_value();
            ready.wait();
            observed.store(cancelled.load(std::memory_order_acquire));
        });
    started_future.wait();
    job.cancel();
    release.set_value();
    job.wait();
    assert(ran.load());
    assert(observed.load());
    assert(job.cancelled());
}

// A job cancelled before its thread gets going does no work at all, which is
// the guarantee the pre-start check exists for. The callback is allowed to run
// (the thread may already have started), so the assertion is one-sided: it may
// never run against anything but the pinned snapshot.
void cancellation_racing_publication_never_corrupts_a_pinned_snapshot() {
    EvaluationGraph graph;
    auto scene = scene_with_cube("Cube");
    const auto object = scene.objects().begin()->first;
    static_cast<void>(graph.publish(scene));

    for (int iteration = 0; iteration < 64; ++iteration) {
        const auto pinned = graph.snapshot();
        const auto expected_name = pinned->scene.objects().at(object).name;
        const auto expected_hash = pinned->content_hash;
        const auto expected_revision = pinned->revision;

        std::atomic_bool observed_mismatch{false};
        std::atomic_bool observed_run{false};
        auto job = graph.schedule_cancellable(
            {object}, [&](const SceneSnapshot &snapshot,
                          const std::vector<EvaluationStamp> &stamps,
                          const std::atomic_bool &cancelled) {
                observed_run.store(true);
                // Read the snapshot repeatedly while the owner thread
                // publishes newer ones. An immutable snapshot must never
                // change under a worker, and cancellation must not change what
                // it sees either.
                for (int spin = 0; spin < 256; ++spin) {
                    if (snapshot.revision != expected_revision ||
                        snapshot.content_hash != expected_hash ||
                        snapshot.scene.objects().at(object).name !=
                            expected_name ||
                        stamps.size() != 1 || stamps.front().object != object)
                        observed_mismatch.store(true);
                    if (cancelled.load(std::memory_order_acquire))
                        return;
                }
            });

        // Two writers of the graph's own state are not allowed, so publication
        // stays on this thread; only cancel() goes to another.
        std::thread canceller([&job] { job.cancel(); });
        const auto error = scene.apply(
            {{RenameObject{object, "Cube" + std::to_string(iteration)}}});
        assert(!error);
        static_cast<void>(graph.publish(scene));
        job.wait();
        canceller.join();

        assert(!observed_mismatch.load());
        static_cast<void>(observed_run.load()); // may or may not have started
        // The pinned snapshot is still the one that was captured, untouched by
        // the publish that happened while the job held it.
        assert(pinned->revision == expected_revision);
        assert(pinned->content_hash == expected_hash);
        assert(pinned->scene.objects().at(object).name == expected_name);
    }
}

// The cursor is what turns "the graph knows" into "the renderer recomputes the
// right thing". A rename must not read as a pose change; a transform must.
void the_cursor_separates_a_rename_from_a_move() {
    EvaluationGraph graph;
    auto scene = scene_with_cube("Cube");
    const auto object = scene.objects().begin()->first;
    static_cast<void>(graph.publish(scene));

    EvaluationCursor cursor;
    const auto first = cursor.advance(graph);
    assert(first.first);
    assert(first.any() && first.poses_changed());
    assert(first.revision == 1);
    assert(cursor.pinned()->revision == 1);

    // Nothing published: nothing to do.
    const auto idle = cursor.advance(graph);
    assert(!idle.any() && !idle.poses_changed());
    assert(idle.invalidated.empty());

    // A rename invalidates the object without moving it.
    auto renamed = scene.apply({{RenameObject{object, "Renamed"}}});
    assert(!renamed);
    static_cast<void>(graph.publish(scene));
    const auto rename_delta = cursor.advance(graph);
    assert(rename_delta.any());
    assert(rename_delta.invalidated.size() == 1 &&
           rename_delta.invalidated.front() == object);
    assert(!rename_delta.transforms_changed);
    assert(!rename_delta.membership_changed);
    assert(!rename_delta.poses_changed());

    // A transform does move it.
    Transform moved;
    moved.translation = {1.F, 2.F, 3.F};
    auto transformed = scene.apply({{SetObjectTransform{object, moved}}});
    assert(!transformed);
    static_cast<void>(graph.publish(scene));
    const auto move_delta = cursor.advance(graph);
    assert(move_delta.transforms_changed && move_delta.poses_changed());
    assert(!move_delta.membership_changed);

    // So does creating one.
    const auto added = scene.allocate_id<ObjectId>();
    auto created = scene.apply({{CreateObject{{added, "Added", {}, {}}}}});
    assert(!created);
    static_cast<void>(graph.publish(scene));
    const auto create_delta = cursor.advance(graph);
    assert(create_delta.membership_changed && create_delta.poses_changed());

    // And deleting one.
    auto deleted = scene.apply({{DeleteObject{added}}});
    assert(!deleted);
    static_cast<void>(graph.publish(scene));
    const auto delete_delta = cursor.advance(graph);
    assert(delete_delta.membership_changed && delete_delta.poses_changed());

    // reset() makes the next frame a first frame again, for a consumer that
    // dropped its caches for a reason the graph cannot see.
    cursor.reset();
    const auto restarted = cursor.advance(graph);
    assert(restarted.first && restarted.poses_changed());
}

} // namespace

int main() {
    Scene scene;
    const auto mesh = scene.allocate_id<MeshId>();
    const auto object = scene.allocate_id<ObjectId>();
    assert(!scene.apply({{CreateMesh{make_cube_mesh(mesh)},
                          CreateObject{{object, "Cube", mesh, {}}}}}));

    EvaluationGraph graph;
    assert(graph.publish(scene) == 1);
    const auto first = graph.snapshot();
    const auto stamp = graph.stamp(object);
    assert(graph.valid(stamp));

    // A worker's snapshot remains unchanged after the editor publishes a new
    // one.
    auto edit = scene;
    assert(!edit.apply({{RenameObject{object, "Renamed"}}}));
    assert(graph.publish(edit) == 2);
    assert(first->scene.objects().at(object).name == "Cube");
    assert(!graph.valid(stamp));
    const auto changed = graph.invalidated_since(*first);
    assert(changed.size() == 1 && changed.front() == object);

    // Publishing equivalent content does not invalidate evaluation caches.
    assert(graph.publish(edit) == 2);
    const auto second = graph.snapshot();
    assert(graph.invalidated_since(*second).empty());

    // Display-side dependencies participate in the same revision boundary,
    // without placing their large geometry in the transactional Scene.
    assert(graph.publish(edit, 17) == 3);
    assert(graph.snapshot()->render_hash == 17);
    assert(graph.publish(edit, 17) == 3);

    // Jobs retain the immutable snapshot captured at scheduling time even when
    // the graph publishes a newer scene before the worker is released.
    std::promise<void> release;
    auto ready = release.get_future().share();
    std::string evaluated_name;
    const auto expected_stamp = graph.stamp(object);
    auto job = graph.schedule(
        object, [&](const SceneSnapshot &snapshot, EvaluationStamp captured) {
            ready.wait();
            evaluated_name = snapshot.scene.objects().at(object).name;
            assert(captured == expected_stamp);
        });
    auto newer = edit;
    assert(!newer.apply({{RenameObject{object, "Newest"}}}));
    assert(graph.publish(newer) == 4);
    release.set_value();
    job.wait();
    assert(evaluated_name == "Renamed");

    // A batch captures one immutable scene and de-duplicates repeated IDs.
    std::vector<ObjectId> requested{object, object, ObjectId{999999}};
    std::vector<EvaluationStamp> batch_stamps;
    auto batch = graph.schedule_many(
        requested, [&](const SceneSnapshot &snapshot,
                       const std::vector<EvaluationStamp> &stamps) {
            assert(snapshot.revision == 4);
            batch_stamps = stamps;
        });
    batch.wait();
    assert(batch_stamps.size() == 2);
    assert(batch_stamps[0].object == object);
    assert(batch_stamps[1].object == ObjectId{999999});

    // Latest-result jobs reject work captured before a newer publication. This
    // is the gate an interactive renderer uses before replacing a cache entry.
    const auto stale = graph.snapshot();
    assert(graph.is_current(*stale));
    auto newest = newer;
    assert(!newest.apply({{RenameObject{object, "Newest again"}}}));
    assert(graph.publish(newest) == 5);
    assert(!graph.is_current(*stale));
    int stale_commits = 0;
    assert(!graph.commit_if_current(*stale, [&] { ++stale_commits; }));
    assert(stale_commits == 0);
    auto latest = graph.schedule_latest(
        object, [&](const SceneSnapshot &snapshot, EvaluationStamp) {
            assert(snapshot.revision == 5);
        });
    latest.wait();
    assert(graph.snapshot()->revision == 5);

    // Cancellation is cooperative but observable by callers even when a worker
    // has already reached its callback boundary.
    auto cancelled =
        graph.schedule(object, [](const SceneSnapshot &, EvaluationStamp) {});
    cancelled.cancel();
    cancelled.wait();
    assert(cancelled.cancelled());

    a_running_callback_observes_its_own_cancellation();
    cancellation_racing_publication_never_corrupts_a_pinned_snapshot();
    the_cursor_separates_a_rename_from_a_move();
    std::cout << "evaluation graph ok\n";
}
