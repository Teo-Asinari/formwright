#include "dcc/headless_reference.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace dcc;

namespace {

// Small enough that the whole file runs in a couple of seconds under a
// sanitizer, large enough that several row bands exist and the thread count
// actually varies the decomposition.
HeadlessRenderSettings test_settings() {
    HeadlessRenderSettings settings;
    settings.width = 96;
    settings.height = 64;
    settings.supersample = 2;
    settings.rows_per_task = 4;
    settings.env_width = 64;
    settings.env_height = 32;
    settings.env_levels = 3;
    settings.prefilter_samples = 16;
    settings.brdf_size = 16;
    settings.brdf_samples = 64;
    return settings;
}

Scene two_cube_scene() {
    Scene scene;
    const auto mesh = scene.allocate_id<MeshId>();
    const auto material = scene.allocate_id<MaterialId>();
    const auto left = scene.allocate_id<ObjectId>();
    const auto right = scene.allocate_id<ObjectId>();
    Transform offset;
    offset.translation = {1.6F, 0.35F, -0.4F};
    offset.rotation = {0.F, 0.6F, 0.F};
    offset.scale = {0.7F, 1.4F, 0.7F};
    const auto error = scene.apply(
        {{CreateMesh{make_cube_mesh(mesh)},
          CreateMaterial{Material{material, "Clay"}},
          CreateObject{{left, "Left", mesh, material, {}}},
          CreateObject{{right, "Right", mesh, material, offset}}}});
    assert(!error);
    return scene;
}

ObjectId first_object(const Scene &scene) {
    return scene.objects().begin()->first;
}

void the_same_snapshot_renders_the_same_bytes_every_time() {
    EvaluationGraph graph;
    const auto scene = two_cube_scene();
    static_cast<void>(graph.publish(scene));
    const auto snapshot = graph.snapshot();
    const auto settings = test_settings();

    auto reference = render_headless(*snapshot, settings);
    assert(!reference.empty());
    assert(reference.width == settings.width &&
           reference.height == settings.height);
    assert(reference.rgba.size() ==
           static_cast<std::size_t>(settings.width) * settings.height * 4);
    assert(reference.revision == snapshot->revision);
    assert(reference.scene_hash == snapshot->content_hash);

    for (int repeat = 0; repeat < 4; ++repeat) {
        const auto again = render_headless(*snapshot, settings);
        assert(again.rgba == reference.rgba);
        assert(again.content_hash == reference.content_hash);
    }

    // Guard against a vacuous pass: an all-one-colour frame would be
    // bit-stable for uninteresting reasons. The frame has to contain a lit
    // object, a shadowed floor and a sky.
    std::set<std::uint32_t> distinct;
    for (std::size_t i = 0; i + 3 < reference.rgba.size(); i += 4)
        distinct.insert(static_cast<std::uint32_t>(reference.rgba[i]) << 16 |
                        static_cast<std::uint32_t>(reference.rgba[i + 1])
                            << 8 |
                        static_cast<std::uint32_t>(reference.rgba[i + 2]));
    assert(distinct.size() > 60);
    // Every pixel is opaque, and the alpha channel is not accidentally zero.
    for (std::size_t i = 3; i < reference.rgba.size(); i += 4)
        assert(reference.rgba[i] == 255U);
}

// Determinism on its own can be satisfied by a blank frame, so this is the
// check that the renderer is actually drawing the snapshot: a unit cube seen
// down +Z has to land in the middle of the frame at the half-width the pinhole
// projection predicts.
void a_cube_lands_where_the_projection_says_it_does() {
    Scene scene;
    const auto mesh = scene.allocate_id<MeshId>();
    const auto object = scene.allocate_id<ObjectId>();
    const auto error =
        scene.apply({{CreateMesh{make_cube_mesh(mesh)},
                      CreateObject{{object, "Cube", mesh, {}, {}}}}});
    assert(!error);
    EvaluationGraph graph;
    static_cast<void>(graph.publish(scene));

    auto settings = test_settings();
    settings.width = 64;
    settings.height = 64;
    settings.supersample = 1;
    settings.ground_plane = false;
    RenderCamera camera;
    camera.position = {0.F, 0.F, 3.F};
    camera.target = {0.F, 0.F, 0.F};
    camera.fov_y = 0.7F;
    settings.camera = camera;
    const auto image = render_headless(*graph.snapshot(), settings);
    assert(!image.empty());

    // The sky is a gradient in every direction and crosses the cube's own
    // brightness somewhere, so the silhouette is isolated by differencing
    // against the same frame with nothing in it rather than by thresholding.
    EvaluationGraph bare;
    static_cast<void>(bare.publish(Scene{}));
    const auto sky = render_headless(*bare.snapshot(), settings);
    assert(sky.rgba.size() == image.rgba.size());

    int min_x = 64, max_x = -1, min_y = 64, max_y = -1;
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            const auto index = (static_cast<std::size_t>(y) * 64 +
                                static_cast<std::size_t>(x)) *
                               4;
            if (image.rgba[index] == sky.rgba[index] &&
                image.rgba[index + 1] == sky.rgba[index + 1] &&
                image.rgba[index + 2] == sky.rgba[index + 2])
                continue;
            min_x = std::min(min_x, x);
            max_x = std::max(max_x, x);
            min_y = std::min(min_y, y);
            max_y = std::max(max_y, y);
        }
    assert(max_x >= min_x && max_y >= min_y);
    // Half the cube subtends 0.5 / 2.5 at the eye and the frame half-height is
    // tan(fov / 2), so the silhouette covers that fraction of 32 pixels either
    // side of the centre, on both axes.
    const float expected = (0.5F / 2.5F) / std::tan(0.35F) * 32.F;
    assert(std::fabs(static_cast<float>(min_x) - (32.F - expected)) <= 1.5F);
    assert(std::fabs(static_cast<float>(max_x) - (32.F + expected - 1.F)) <=
           1.5F);
    assert(std::fabs(static_cast<float>(min_y) - (32.F - expected)) <= 1.5F);
    assert(std::fabs(static_cast<float>(max_y) - (32.F + expected - 1.F)) <=
           1.5F);
}

// The shadow ray is the only thing in the render that walks the BVH twice, and
// a floor with no shadow on it would still be perfectly deterministic. Taking
// the caster away has to change the picture, and may only ever brighten it.
void the_floor_catches_a_shadow() {
    EvaluationGraph graph;
    static_cast<void>(graph.publish(two_cube_scene()));
    auto lit = test_settings();
    lit.ground_plane = true;
    auto unshadowed = lit;
    assert(!unshadowed.lights.empty());
    unshadowed.lights[0].casts_shadow = false;

    const auto with_shadow = render_headless(*graph.snapshot(), lit);
    const auto without = render_headless(*graph.snapshot(), unshadowed);
    assert(with_shadow.content_hash != without.content_hash);
    std::size_t darker = 0;
    for (std::size_t i = 0; i + 3 < with_shadow.rgba.size(); i += 4) {
        assert(with_shadow.rgba[i] <=
               without.rgba[i]); // a shadow only removes light
        if (with_shadow.rgba[i] + 4 < without.rgba[i])
            ++darker;
    }
    assert(darker > 100);
}

void the_thread_count_cannot_change_the_bytes() {
    EvaluationGraph graph;
    static_cast<void>(graph.publish(two_cube_scene()));
    const auto snapshot = graph.snapshot();
    auto settings = test_settings();

    settings.threads = 1;
    const auto reference = render_headless(*snapshot, settings);
    assert(!reference.empty());

    for (const std::uint32_t threads : {1U, 2U, 3U, 5U, 8U, 16U}) {
        settings.threads = threads;
        const auto image = render_headless(*snapshot, settings);
        assert(image.rgba == reference.rgba);
        assert(image.content_hash == reference.content_hash);
    }

    // Repeat the widest decomposition: the row bands are handed out by an
    // atomic counter, so a different interleaving is taken on nearly every
    // pass. If any float were accumulated across threads this is where it
    // would show.
    settings.threads = 16;
    for (int repeat = 0; repeat < 8; ++repeat)
        assert(render_headless(*snapshot, settings).content_hash ==
               reference.content_hash);

    // The band size changes which rows a task owns without changing the pixel
    // arithmetic, so it must be invisible too.
    for (const std::uint32_t rows : {1U, 3U, 7U, 64U, 1000U}) {
        settings.rows_per_task = rows;
        assert(render_headless(*snapshot, settings).content_hash ==
               reference.content_hash);
    }
}

void equivalent_content_renders_identically_and_an_edit_does_not() {
    EvaluationGraph graph;
    auto scene = two_cube_scene();
    static_cast<void>(graph.publish(scene));
    const auto settings = test_settings();
    const auto before = render_headless(*graph.snapshot(), settings);

    // Publishing the same content is a no-op, so the render is the same
    // render.
    static_cast<void>(graph.publish(scene));
    const auto unchanged = render_headless(*graph.snapshot(), settings);
    assert(unchanged.content_hash == before.content_hash);
    assert(unchanged.revision == before.revision);

    // A moved object has to change the picture, or the determinism assertions
    // above are measuring a constant.
    Transform moved;
    moved.translation = {-0.9F, 0.75F, 0.6F};
    const auto error =
        scene.apply({{SetObjectTransform{first_object(scene), moved}}});
    assert(!error);
    static_cast<void>(graph.publish(scene));
    const auto after = render_headless(*graph.snapshot(), settings);
    assert(after.content_hash != before.content_hash);
    assert(after.revision == before.revision + 1);

    // A rename does not touch geometry, so the pixels must be identical even
    // though the snapshot revision moved on.
    const auto rename =
        scene.apply({{RenameObject{first_object(scene), "Renamed"}}});
    assert(!rename);
    static_cast<void>(graph.publish(scene));
    const auto renamed = render_headless(*graph.snapshot(), settings);
    assert(renamed.content_hash == after.content_hash);
    assert(renamed.revision == after.revision + 1);
}

void a_scheduled_render_is_pinned_to_the_snapshot_it_captured() {
    EvaluationGraph graph;
    auto scene = two_cube_scene();
    static_cast<void>(graph.publish(scene));
    const auto pinned = graph.snapshot();
    auto settings = test_settings();
    settings.threads = 4;
    const auto expected = render_headless(*pinned, settings);

    auto [job, output] = schedule_headless_render(graph, settings);
    // Publish a different scene while the render is in flight. The job
    // captured the earlier snapshot, so this must not reach it.
    Transform moved;
    moved.translation = {2.5F, -1.F, 3.F};
    const auto error =
        scene.apply({{SetObjectTransform{first_object(scene), moved}}});
    assert(!error);
    const auto newer = graph.publish(scene);
    assert(newer == pinned->revision + 1);

    job.wait();
    assert(output->complete);
    assert(output->image.revision == pinned->revision);
    assert(output->image.scene_hash == pinned->content_hash);
    assert(output->image.content_hash == expected.content_hash);
    assert(output->image.rgba == expected.rgba);

    // And the newer snapshot renders to something else, so the assertion above
    // is not passing because both scenes look the same.
    assert(render_headless(*graph.snapshot(), settings).content_hash !=
           expected.content_hash);
}

void a_cancelled_render_produces_nothing_at_all() {
    EvaluationGraph graph;
    static_cast<void>(graph.publish(two_cube_scene()));
    const auto settings = test_settings();

    // Deterministic half: a flag that is already set stops the render before
    // it writes a pixel, and the result reports the snapshot rather than a
    // partial frame.
    std::atomic_bool cancelled{true};
    const auto abandoned =
        render_headless(*graph.snapshot(), settings, &cancelled);
    assert(abandoned.empty());
    assert(abandoned.content_hash == 0);
    assert(abandoned.revision == graph.snapshot()->revision);

    // Racing half: cancel a scheduled render from another thread. The job
    // either finishes -- in which case it must be the correct, complete image
    // -- or it abandons, in which case `complete` stays false and nothing
    // partial is published. It must never be complete with the wrong pixels.
    auto heavy = settings;
    heavy.width = 160;
    heavy.height = 120;
    heavy.supersample = 2;
    heavy.threads = 4;
    const auto reference = render_headless(*graph.snapshot(), heavy);
    for (int attempt = 0; attempt < 4; ++attempt) {
        auto [job, output] = schedule_headless_render(graph, heavy);
        std::thread canceller([&job] { job.cancel(); });
        job.wait();
        canceller.join();
        assert(job.cancelled());
        if (output->complete) {
            assert(output->image.content_hash == reference.content_hash);
        } else {
            assert(output->image.empty());
        }
    }
}

void the_ppm_encoding_is_stable_and_round_trips_to_disk() {
    EvaluationGraph graph;
    static_cast<void>(graph.publish(two_cube_scene()));
    auto settings = test_settings();
    settings.width = 8;
    settings.height = 4;
    const auto image = render_headless(*graph.snapshot(), settings);
    const auto body = encode_ppm(image);
    assert(body.rfind("P6\n8 4\n255\n", 0) == 0);
    assert(body.size() == std::string("P6\n8 4\n255\n").size() + 8U * 4U * 3U);

    const auto path =
        std::filesystem::temp_directory_path() /
        ("formwright_headless_" + std::to_string(image.content_hash) + ".ppm");
    write_ppm(path, image);
    std::ifstream file(path, std::ios::binary);
    const std::string round_trip{std::istreambuf_iterator<char>(file),
                                 std::istreambuf_iterator<char>()};
    file.close();
    std::filesystem::remove(path);
    assert(round_trip == body);

    assert(hex_hash(0) == "0000000000000000");
    assert(hex_hash(0xfeedfacecafebeefULL) == "feedfacecafebeef");
}

// The snapshot the render sees is the one the graph handed the job, and an
// empty scene must still produce a well-formed frame rather than a crash.
void an_empty_scene_still_renders() {
    EvaluationGraph graph;
    static_cast<void>(graph.publish(Scene{}));
    auto settings = test_settings();
    settings.width = 16;
    settings.height = 16;
    const auto image = render_headless(*graph.snapshot(), settings);
    assert(!image.empty());
    assert(image.rgba.size() == 16U * 16U * 4U);
    settings.threads = 4;
    assert(render_headless(*graph.snapshot(), settings).content_hash ==
           image.content_hash);

    // A zero-sized frame is a request for nothing, not an error.
    settings.width = 0;
    const auto nothing = render_headless(*graph.snapshot(), settings);
    assert(nothing.empty());
}

} // namespace

int main() {
    the_same_snapshot_renders_the_same_bytes_every_time();
    a_cube_lands_where_the_projection_says_it_does();
    the_floor_catches_a_shadow();
    the_thread_count_cannot_change_the_bytes();
    equivalent_content_renders_identically_and_an_edit_does_not();
    a_scheduled_render_is_pinned_to_the_snapshot_it_captured();
    a_cancelled_render_produces_nothing_at_all();
    the_ppm_encoding_is_stable_and_round_trips_to_disk();
    an_empty_scene_still_renders();
    std::cout << "headless render ok\n";
    return 0;
}
