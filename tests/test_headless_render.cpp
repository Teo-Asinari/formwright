#include "dcc/headless_render.hpp"

#include <cassert>
#include <iostream>

using namespace dcc;

int main() {
    Scene scene;
    const auto mesh = scene.allocate_id<MeshId>();
    const auto object = scene.allocate_id<ObjectId>();
    Mesh triangle{mesh,
                  "Triangle",
                  std::vector<Vertex>{{{-1.0F, -1.0F, 0.0F}, {}},
                                      {{1.0F, -1.0F, 0.0F}, {}},
                                      {{0.0F, 1.0F, 0.0F}, {}}},
                  {0, 1, 2}};
    assert(!scene.apply({{CreateMesh{triangle},
                          CreateObject{{object, "Triangle", mesh, {}}}}}));

    EvaluationGraph graph;
    assert(graph.publish(scene) == 1);
    const auto first = render_evaluation(graph, {32, 24});
    const auto second = render_evaluation(graph, {32, 24});
    assert(first.image_hash == second.image_hash);
    assert(first.covered_pixels > 0 && first.object_count == 1 &&
           first.triangle_count == 1);
    assert(first.rgba.size() == 32U * 24U * 4U);

    auto moved = scene;
    assert(!moved.apply({{SetObjectTransform{
        object, {{1.0F, 0.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}}}}));
    assert(graph.publish(moved) == 2);
    const auto changed = render_evaluation(graph, {32, 24});
    // The camera fits the scene, so a rigid translation may preserve pixels;
    // the evaluation identity must still advance.
    assert(changed.revision == 2 &&
           changed.content_hash != first.content_hash);
    bool threw = false;
    try {
        (void)render_evaluation(graph, {0, 24});
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    assert(threw);
    std::cout << "headless render ok\n";
}
