#include "dcc/mesh_edit.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

dcc::PreviewVertex at(float x, float y, float z) {
    return {{x, y, z}, {0.F, 0.F, 1.F}, 0.F, 0.F};
}

dcc::EditableMesh sample() {
    dcc::EditableMesh mesh;
    mesh.vertices = {at(0, 0, 0), at(1, 0, 0), at(0, 1, 0), at(1, 1, 0),
                     at(3, 0, 0), at(4, 0, 0), at(3, 1, 0)};
    mesh.indices = {0, 1, 2, 2, 1, 3, 4, 5, 6};
    return mesh;
}

} // namespace

int main() {
    const auto mesh = sample();
    auto faces = dcc::make_selection(mesh, dcc::SelectMode::face);
    dcc::MeshHit hit;
    hit.face = 0;
    hit.u = 0.2F;
    hit.v = 0.2F;
    hit.point = {0.2F, 0.2F, 0.F};
    dcc::select_hit(mesh, faces, hit, dcc::SelectOp::replace);
    const auto split = dcc::split_selected(mesh, faces);
    require(split.has_value(), "one selected face should split");
    require(split->moved.face_count() == 1, "moved mesh keeps the face");
    require(split->kept.face_count() == 2, "the other faces stay");
    auto has_point = [](const dcc::EditableMesh &side, float x, float y) {
        for (const auto &vertex : side.vertices)
            if (std::fabs(vertex.position.x - x) < 1.0e-5F &&
                std::fabs(vertex.position.y - y) < 1.0e-5F)
                return true;
        return false;
    };
    require(has_point(split->kept, 1.F, 0.F) &&
                has_point(split->kept, 0.F, 1.F),
            "the mesh left behind keeps the cut edge");
    require(has_point(split->moved, 1.F, 0.F) &&
                has_point(split->moved, 0.F, 1.F),
            "the split mesh copies the cut edge");

    auto all = dcc::make_selection(mesh, dcc::SelectMode::face);
    dcc::select_all(all, true);
    require(!dcc::split_selected(mesh, all),
            "selecting everything does not split");
    dcc::select_all(all, false);
    require(!dcc::split_selected(mesh, all),
            "selecting nothing does not split");

    auto verts = dcc::make_selection(mesh, dcc::SelectMode::vertex);
    dcc::paint_select(mesh, verts, {0.1F, 0.1F, 0.F}, 0.3F, false);
    require(verts.vertex[0] != 0, "paint selects the nearby vertex");
    require(verts.vertex[4] == 0, "paint does not reach the far island");
    auto one_corner = dcc::make_selection(mesh, dcc::SelectMode::vertex);
    one_corner.vertex[0] = 1;
    require(!dcc::split_selected(mesh, one_corner),
            "a partly selected face stays put");
    verts.vertex[0] = verts.vertex[1] = verts.vertex[2] = 1;
    const auto by_vertex = dcc::split_selected(mesh, verts);
    require(by_vertex && by_vertex->moved.face_count() == 1,
            "a fully selected face splits in vertex mode");

    auto edges = dcc::make_selection(mesh, dcc::SelectMode::edge);
    for (int corner = 0; corner < 3; ++corner)
        edges.edge[edges.face_edge[static_cast<std::size_t>(corner)]] = 1;
    const auto by_edge = dcc::split_selected(mesh, edges);
    require(by_edge && by_edge->moved.face_count() == 1,
            "selecting every edge of a face splits it");

    auto linked = dcc::make_selection(mesh, dcc::SelectMode::face);
    dcc::select_linked(mesh, linked, 0, dcc::SelectOp::replace);
    require(linked.face[0] != 0 && linked.face[1] != 0,
            "linked selection crosses a shared vertex");
    require(linked.face[2] == 0, "linked selection stops at a gap");
    dcc::invert_selection(linked);
    require(linked.face[0] == 0 && linked.face[2] != 0,
            "invert swaps the active domain");
    dcc::paint_select(mesh, verts, {0.1F, 0.1F, 0.F}, 0.3F, true);
    require(verts.vertex[0] == 0, "subtract paint clears a vertex");

    const auto picked =
        dcc::pick_mesh_face(mesh, {0.2F, 0.2F, 1.F}, {0.F, 0.F, -1.F});
    require(picked && picked->face == 0, "the ray hits the first triangle");
    std::cout << "mesh edit tests passed\n";
    return 0;
}
