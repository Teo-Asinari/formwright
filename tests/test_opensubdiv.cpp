#include "dcc/core.hpp"
#include "dcc/opensubdiv.hpp"

#include <stdexcept>

using namespace dcc;
void require(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

int main() {
    const auto input = make_cube_mesh(MeshId{42}, "Subdivision source");
    const auto refined = subdivide_catmull_clark(input, 2);
    require(refined.id == input.id && refined.name == input.name,
            "mesh identity was not preserved");
    require(refined.vertices.size() > input.vertices.size(),
            "refinement did not create vertices");
    require(refined.indices.size() > input.indices.size(),
            "refinement did not create faces");
    require(input.vertices.size() == 24 && input.indices.size() == 36,
            "input ownership was modified");
    Scene scene;
    require(!scene.apply({{CreateMesh{refined}}}),
            "refined bulk geometry is invalid");
    bool rejected = false;
    try {
        auto invalid = input;
        invalid.indices.back() = 9999;
        (void)subdivide_catmull_clark(invalid, 1);
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    require(rejected, "invalid index was accepted");
}
