#include "dcc/primitives.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <map>
#include <set>
#include <string>

using namespace dcc;

namespace {

constexpr PrimitiveKind kAll[]{
    PrimitiveKind::plane,      PrimitiveKind::cube,
    PrimitiveKind::circle,     PrimitiveKind::uv_sphere,
    PrimitiveKind::ico_sphere, PrimitiveKind::cylinder,
    PrimitiveKind::cone,       PrimitiveKind::torus,
    PrimitiveKind::grid};

void check(bool ok, const std::string &what) {
    if (ok)
        return;
    std::cerr << "primitive check failed: " << what << '\n';
    std::abort();
}

float area_of(Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 ab{b.x - a.x, b.y - a.y, b.z - a.z};
    const Vec3 ac{c.x - a.x, c.y - a.y, c.z - a.z};
    const Vec3 n{ab.y * ac.z - ab.z * ac.y, ab.z * ac.x - ab.x * ac.z,
                 ab.x * ac.y - ab.y * ac.x};
    return 0.5F * std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
}

// A closed surface has every edge used by exactly two triangles in opposite
// directions. Plane, circle and grid are open sheets and are excluded; the
// rest are solids and a hole in one is a hole in the shading too.
bool closed(const PrimitiveMesh &mesh) {
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> edges;
    std::map<std::tuple<long long, long long, long long>, std::uint32_t> reps;
    const auto weld = [&](std::uint32_t index) {
        // Positions, not indices: the seam column and the per-face cube
        // corners are deliberate duplicates, and topology is a question about
        // the surface.
        const auto &p = mesh.vertices[index].position;
        const std::tuple key{std::llround(p.x * 100000.0),
                             std::llround(p.y * 100000.0),
                             std::llround(p.z * 100000.0)};
        const auto [it, inserted] =
            reps.emplace(key, static_cast<std::uint32_t>(reps.size()));
        return it->second;
    };
    for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const std::uint32_t v[3]{weld(mesh.indices[t]),
                                 weld(mesh.indices[t + 1]),
                                 weld(mesh.indices[t + 2])};
        for (int k = 0; k < 3; ++k) {
            const auto a = v[k], b = v[(k + 1) % 3];
            if (a == b)
                return false;
            edges[std::minmax(a, b)] += 1;
        }
    }
    for (const auto &[edge, count] : edges)
        if (count != 2)
            return false;
    return true;
}

} // namespace

int main() {
    for (const auto kind : kAll) {
        const std::string name = primitive_name(kind);
        const auto params = primitive_defaults(kind);
        const auto mesh = build_primitive(kind, params);
        check(!mesh.vertices.empty(), name + ": no vertices");
        check(mesh.indices.size() >= 3 && mesh.indices.size() % 3 == 0,
              name + ": index count");

        for (const auto index : mesh.indices)
            check(index < mesh.vertices.size(), name + ": index out of range");

        for (const auto &v : mesh.vertices) {
            check(std::isfinite(v.position.x) && std::isfinite(v.position.y) &&
                      std::isfinite(v.position.z),
                  name + ": non-finite position");
            // UVs inside the unit square is what makes a primitive paintable
            // on arrival; the ico sphere's wrap fix can push u to 2 at the
            // seam, so it is allowed one wrap and no more.
            const float u_limit =
                kind == PrimitiveKind::ico_sphere ? 2.0001F : 1.0001F;
            check(v.u >= -0.0001F && v.u <= u_limit,
                  name + ": u out of range");
            check(v.v >= -0.0001F && v.v <= 1.0001F,
                  name + ": v out of range");
            const float n =
                std::sqrt(v.normal.x * v.normal.x + v.normal.y * v.normal.y +
                          v.normal.z * v.normal.z);
            check(std::fabs(n - 1.F) < 1e-3F,
                  name + ": normal not unit length");
        }

        // A degenerate triangle has no normal and renders as a black speck,
        // which is exactly the pole artefact the sphere generator exists to
        // avoid.
        for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
            check(area_of(mesh.vertices[mesh.indices[t]].position,
                          mesh.vertices[mesh.indices[t + 1]].position,
                          mesh.vertices[mesh.indices[t + 2]].position) > 1e-9F,
                  name + ": degenerate triangle");

        const bool solid = kind != PrimitiveKind::plane &&
                           kind != PrimitiveKind::circle &&
                           kind != PrimitiveKind::grid;
        if (solid)
            check(closed(mesh), name + ": surface is not closed");
        // And the check must discriminate: an open sheet has border edges used
        // once, so a closed() that returned true for everything would be
        // useless.
        else
            check(!closed(mesh), name + ": open sheet reported as closed");
    }

    // Radius is honoured, and a sphere's vertices all sit on it.
    {
        PrimitiveParams p = primitive_defaults(PrimitiveKind::uv_sphere);
        p.radius = 2.F;
        const auto mesh = build_primitive(PrimitiveKind::uv_sphere, p);
        for (const auto &v : mesh.vertices) {
            const float r = std::sqrt(v.position.x * v.position.x +
                                      v.position.y * v.position.y +
                                      v.position.z * v.position.z);
            check(std::fabs(r - 2.F) < 1e-3F,
                  "uv_sphere: vertex off the radius");
        }
    }

    // Segments and rings actually change the mesh, in the direction claimed.
    {
        PrimitiveParams coarse = primitive_defaults(PrimitiveKind::uv_sphere);
        coarse.segments = 8;
        coarse.rings = 4;
        PrimitiveParams fine = coarse;
        fine.segments = 64;
        fine.rings = 32;
        check(build_primitive(PrimitiveKind::uv_sphere, fine).indices.size() >
                  build_primitive(PrimitiveKind::uv_sphere, coarse)
                      .indices.size(),
              "uv_sphere: more segments must mean more triangles");
    }

    // Out-of-range input is clamped rather than producing a degenerate mesh:
    // the adjust-last panel drives these values directly from key repeats.
    {
        PrimitiveParams broken{};
        broken.segments = 0;
        broken.rings = 0;
        broken.radius = -5.F;
        broken.size = 0.F;
        broken.minor_radius = 0.F;
        broken.divisions = 0;
        broken.subdivisions = 99;
        for (const auto kind : kAll) {
            const auto mesh = build_primitive(kind, broken);
            check(!mesh.vertices.empty() && !mesh.indices.empty(),
                  std::string(primitive_name(kind)) +
                      ": clamped build produced nothing");
        }
        PrimitiveParams nan_params = primitive_defaults(PrimitiveKind::torus);
        nan_params.radius = std::nanf("");
        const auto mesh = build_primitive(PrimitiveKind::torus, nan_params);
        for (const auto &v : mesh.vertices)
            check(std::isfinite(v.position.x),
                  "torus: NaN radius leaked into positions");
    }

    // Every field a kind advertises must name exactly one member, and the
    // panel relies on the ranges being sane.
    for (const auto kind : kAll) {
        const auto fields = primitive_fields(kind);
        check(!fields.empty(),
              std::string(primitive_name(kind)) + ": no editable fields");
        std::set<std::string> seen;
        for (const auto &f : fields) {
            check((f.real != nullptr) != (f.integer != nullptr),
                  std::string(primitive_name(kind)) +
                      ": field must name exactly one member");
            check(f.low < f.high,
                  std::string(primitive_name(kind)) + ": empty field range");
            check(seen.insert(f.name).second,
                  std::string(primitive_name(kind)) +
                      ": duplicate field name");
        }
    }

    std::cout << "primitive mesh tests passed\n";
    return 0;
}
