#include "dcc/primitives.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numbers>

namespace dcc {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kTau = 2.F * kPi;

Vec3 normalized(Vec3 v) {
    const float length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return length > 1e-8F ? Vec3{v.x / length, v.y / length, v.z / length}
                          : Vec3{0.F, 1.F, 0.F};
}

void push(PrimitiveMesh &mesh, Vec3 position, Vec3 normal, float u, float v) {
    mesh.vertices.push_back({position, normal, u, v});
}
void tri(PrimitiveMesh &mesh, std::uint32_t a, std::uint32_t b,
         std::uint32_t c) {
    mesh.indices.push_back(a);
    mesh.indices.push_back(b);
    mesh.indices.push_back(c);
}
void quad(PrimitiveMesh &mesh, std::uint32_t a, std::uint32_t b,
          std::uint32_t c, std::uint32_t d) {
    tri(mesh, a, b, c);
    tri(mesh, a, c, d);
}

// Field tables. Declared per kind so the panel only ever offers parameters the
// generator reads; see PrimitiveField.
constexpr PrimitiveField kSize{"size", &PrimitiveParams::size, nullptr, 0.01F,
                               100.F};
constexpr PrimitiveField kRadius{"radius", &PrimitiveParams::radius, nullptr,
                                 0.01F, 100.F};
constexpr PrimitiveField kDepth{"depth", &PrimitiveParams::depth, nullptr,
                                0.01F, 100.F};
constexpr PrimitiveField kMinor{"minor radius", &PrimitiveParams::minor_radius,
                                nullptr, 0.005F, 50.F};
constexpr PrimitiveField kSegments{"segments", nullptr,
                                   &PrimitiveParams::segments, 3.F, 256.F};
constexpr PrimitiveField kRings{"rings", nullptr, &PrimitiveParams::rings, 2.F,
                                256.F};
constexpr PrimitiveField kTubeRings{"tube segments", nullptr,
                                    &PrimitiveParams::rings, 3.F, 256.F};
constexpr PrimitiveField kSubdiv{"subdivisions", nullptr,
                                 &PrimitiveParams::subdivisions, 0.F, 5.F};
constexpr PrimitiveField kDivisions{"divisions", nullptr,
                                    &PrimitiveParams::divisions, 1.F, 200.F};

constexpr std::array kPlaneFields{kSize};
constexpr std::array kCubeFields{kSize};
constexpr std::array kCircleFields{kRadius, kSegments};
constexpr std::array kSphereFields{kRadius, kSegments, kRings};
constexpr std::array kIcoFields{kRadius, kSubdiv};
constexpr std::array kCylinderFields{kRadius, kDepth, kSegments};
constexpr std::array kConeFields{kRadius, kDepth, kSegments};
constexpr std::array kTorusFields{kRadius, kMinor, kSegments, kTubeRings};
constexpr std::array kGridFields{kSize, kDivisions};

// --- generators ------------------------------------------------------------

PrimitiveMesh make_plane(const PrimitiveParams &p) {
    PrimitiveMesh mesh;
    const float h = p.size * 0.5F;
    const Vec3 up{0.F, 1.F, 0.F};
    push(mesh, {-h, 0.F, h}, up, 0.F, 0.F);
    push(mesh, {h, 0.F, h}, up, 1.F, 0.F);
    push(mesh, {h, 0.F, -h}, up, 1.F, 1.F);
    push(mesh, {-h, 0.F, -h}, up, 0.F, 1.F);
    quad(mesh, 0, 1, 2, 3);
    return mesh;
}

PrimitiveMesh make_grid(const PrimitiveParams &p) {
    PrimitiveMesh mesh;
    const auto n = p.divisions;
    const float h = p.size * 0.5F;
    const Vec3 up{0.F, 1.F, 0.F};
    for (std::uint32_t z = 0; z <= n; ++z)
        for (std::uint32_t x = 0; x <= n; ++x) {
            const float fx = static_cast<float>(x) / static_cast<float>(n);
            const float fz = static_cast<float>(z) / static_cast<float>(n);
            push(mesh, {-h + fx * p.size, 0.F, h - fz * p.size}, up, fx, fz);
        }
    const auto stride = n + 1;
    for (std::uint32_t z = 0; z < n; ++z)
        for (std::uint32_t x = 0; x < n; ++x) {
            const auto a = z * stride + x;
            quad(mesh, a, a + 1, a + 1 + stride, a + stride);
        }
    return mesh;
}

PrimitiveMesh make_cube(const PrimitiveParams &p) {
    PrimitiveMesh mesh;
    const float h = p.size * 0.5F;
    // Six independent faces: a cube shares no vertex between faces once
    // normals and UVs differ, and welding them would flat-shade the whole
    // thing wrong. Each face gets its own cell of a 3x2 atlas, inset against
    // bleeding, which is what make_cube_preview already established for the
    // default scene.
    constexpr Vec3 normal[6]{{0, 0, 1},  {1, 0, 0}, {0, 0, -1},
                             {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
    constexpr Vec3 tangent[6]{{1, 0, 0}, {0, 0, -1}, {-1, 0, 0},
                              {0, 0, 1}, {1, 0, 0},  {1, 0, 0}};
    constexpr Vec3 bitangent[6]{{0, 1, 0}, {0, 1, 0},  {0, 1, 0},
                                {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
    constexpr float corner[4][2]{
        {-1.F, -1.F}, {1.F, -1.F}, {1.F, 1.F}, {-1.F, 1.F}};
    constexpr float inset = 0.03F;
    for (std::size_t f = 0; f < 6; ++f) {
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        const auto column = static_cast<float>(f % 3);
        const auto row = static_cast<float>(f / 3);
        for (std::size_t c = 0; c < 4; ++c) {
            const Vec3 position{
                normal[f].x * h + tangent[f].x * corner[c][0] * h +
                    bitangent[f].x * corner[c][1] * h,
                normal[f].y * h + tangent[f].y * corner[c][0] * h +
                    bitangent[f].y * corner[c][1] * h,
                normal[f].z * h + tangent[f].z * corner[c][0] * h +
                    bitangent[f].z * corner[c][1] * h};
            const float s =
                inset + (corner[c][0] * 0.5F + 0.5F) * (1.F - 2.F * inset);
            const float t =
                inset + (corner[c][1] * 0.5F + 0.5F) * (1.F - 2.F * inset);
            push(mesh, position, normal[f], (column + s) / 3.F,
                 (row + t) / 2.F);
        }
        quad(mesh, base, base + 1, base + 2, base + 3);
    }
    return mesh;
}

PrimitiveMesh make_circle(const PrimitiveParams &p) {
    PrimitiveMesh mesh;
    const Vec3 up{0.F, 1.F, 0.F};
    push(mesh, {0.F, 0.F, 0.F}, up, 0.5F, 0.5F);
    for (std::uint32_t i = 0; i < p.segments; ++i) {
        const float a =
            kTau * static_cast<float>(i) / static_cast<float>(p.segments);
        const float c = std::cos(a), s = std::sin(a);
        push(mesh, {c * p.radius, 0.F, -s * p.radius}, up, c * 0.5F + 0.5F,
             s * 0.5F + 0.5F);
    }
    for (std::uint32_t i = 0; i < p.segments; ++i)
        tri(mesh, 0, 1 + i, 1 + (i + 1) % p.segments);
    return mesh;
}

PrimitiveMesh make_uv_sphere(const PrimitiveParams &p) {
    PrimitiveMesh mesh;
    // The seam column is duplicated (i goes to segments inclusive) so u
    // reaches 1.0 instead of wrapping to 0 across the last quad, which would
    // smear the whole texture backwards over that column.
    for (std::uint32_t r = 0; r <= p.rings; ++r) {
        const float v = static_cast<float>(r) / static_cast<float>(p.rings);
        const float phi = v * kPi;
        const float y = std::cos(phi), rad = std::sin(phi);
        for (std::uint32_t i = 0; i <= p.segments; ++i) {
            const float u =
                static_cast<float>(i) / static_cast<float>(p.segments);
            const float theta = u * kTau;
            const Vec3 n{rad * std::cos(theta), y, rad * std::sin(theta)};
            push(mesh, {n.x * p.radius, n.y * p.radius, n.z * p.radius}, n, u,
                 1.F - v);
        }
    }
    const auto stride = p.segments + 1;
    for (std::uint32_t r = 0; r < p.rings; ++r)
        for (std::uint32_t i = 0; i < p.segments; ++i) {
            const auto a = r * stride + i;
            const auto b = a + stride;
            // Pole rows collapse to a point, so emit a triangle rather than a
            // quad with two coincident corners -- a degenerate triangle has no
            // normal and shows up as a black speck at each pole.
            if (r == 0)
                tri(mesh, a, b, b + 1);
            else if (r + 1 == p.rings)
                tri(mesh, a, b, a + 1);
            else
                quad(mesh, a, b, b + 1, a + 1);
        }
    return mesh;
}

PrimitiveMesh make_ico_sphere(const PrimitiveParams &p) {
    const float t = (1.F + std::sqrt(5.F)) * 0.5F;
    std::vector<Vec3> points{{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0},
                             {0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t},
                             {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    for (auto &point : points)
        point = normalized(point);
    std::vector<std::array<std::uint32_t, 3>> faces{
        {0, 11, 5}, {0, 5, 1},  {0, 1, 7},   {0, 7, 10}, {0, 10, 11},
        {1, 5, 9},  {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
        {3, 9, 4},  {3, 4, 2},  {3, 2, 6},   {3, 6, 8},  {3, 8, 9},
        {4, 9, 5},  {2, 4, 11}, {6, 2, 10},  {8, 6, 7},  {9, 8, 1}};
    for (std::uint32_t level = 0; level < p.subdivisions; ++level) {
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t>
            midpoints;
        const auto midpoint = [&](std::uint32_t a, std::uint32_t b) {
            const auto key = std::minmax(a, b);
            const auto found = midpoints.find({key.first, key.second});
            if (found != midpoints.end())
                return found->second;
            const auto index = static_cast<std::uint32_t>(points.size());
            points.push_back(normalized({(points[a].x + points[b].x) * 0.5F,
                                         (points[a].y + points[b].y) * 0.5F,
                                         (points[a].z + points[b].z) * 0.5F}));
            midpoints.emplace(std::pair{key.first, key.second}, index);
            return index;
        };
        std::vector<std::array<std::uint32_t, 3>> next;
        next.reserve(faces.size() * 4);
        for (const auto &f : faces) {
            const auto ab = midpoint(f[0], f[1]), bc = midpoint(f[1], f[2]),
                       ca = midpoint(f[2], f[0]);
            next.push_back({f[0], ab, ca});
            next.push_back({f[1], bc, ab});
            next.push_back({f[2], ca, bc});
            next.push_back({ab, bc, ca});
        }
        faces.swap(next);
    }
    // An icosphere has no seam column to duplicate, so every triangle gets its
    // own three vertices and its own spherical UVs. That costs sharing but is
    // the only way to keep a triangle spanning the u wrap from smearing the
    // texture across the whole sphere.
    PrimitiveMesh mesh;
    mesh.vertices.reserve(faces.size() * 3);
    const auto uv_of = [](Vec3 n) {
        return std::pair{std::atan2(n.z, n.x) / kTau + 0.5F,
                         std::asin(std::clamp(n.y, -1.F, 1.F)) / kPi + 0.5F};
    };
    for (const auto &f : faces) {
        std::array<std::pair<float, float>, 3> uv{
            uv_of(points[f[0]]), uv_of(points[f[1]]), uv_of(points[f[2]])};
        // Pull a triangle that straddles u=0/1 onto one side of the wrap.
        const float lo = std::min({uv[0].first, uv[1].first, uv[2].first});
        const float hi = std::max({uv[0].first, uv[1].first, uv[2].first});
        if (hi - lo > 0.5F)
            for (auto &c : uv)
                if (c.first < 0.5F)
                    c.first += 1.F;
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        for (std::size_t k = 0; k < 3; ++k) {
            const auto n = points[f[k]];
            push(mesh, {n.x * p.radius, n.y * p.radius, n.z * p.radius}, n,
                 uv[k].first, uv[k].second);
        }
        tri(mesh, base, base + 1, base + 2);
    }
    return mesh;
}

// Shared by cylinder and cone: `top_radius` 0 makes the cone, and the apex
// ring collapses to a point the same way the sphere's poles do.
PrimitiveMesh make_tube(const PrimitiveParams &p, float top_radius) {
    PrimitiveMesh mesh;
    const float h = p.depth * 0.5F;
    const float slope = std::atan2(p.radius - top_radius, p.depth);
    const float cs = std::cos(slope), sn = std::sin(slope);
    for (std::uint32_t i = 0; i <= p.segments; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(p.segments);
        const float a = u * kTau;
        const float c = std::cos(a), s = std::sin(a);
        const Vec3 n{c * cs, sn, s * cs};
        push(mesh, {c * p.radius, -h, s * p.radius}, n, u, 0.F);
        push(mesh, {c * top_radius, h, s * top_radius}, n, u, 1.F);
    }
    for (std::uint32_t i = 0; i < p.segments; ++i) {
        const auto a = i * 2;
        if (top_radius > 0.F)
            quad(mesh, a, a + 2, a + 3, a + 1);
        else
            tri(mesh, a, a + 2, a + 1);
    }
    // Caps get their own vertices and a disc UV, because the side's normals
    // and UVs are wrong for a flat face in every respect.
    const auto cap = [&](float y, float ny, float rad) {
        if (!(rad > 0.F))
            return;
        const auto centre = static_cast<std::uint32_t>(mesh.vertices.size());
        push(mesh, {0.F, y, 0.F}, {0.F, ny, 0.F}, 0.5F, 0.5F);
        for (std::uint32_t i = 0; i < p.segments; ++i) {
            const float a =
                kTau * static_cast<float>(i) / static_cast<float>(p.segments);
            const float c = std::cos(a), s = std::sin(a);
            push(mesh, {c * rad, y, s * rad}, {0.F, ny, 0.F}, c * 0.5F + 0.5F,
                 s * 0.5F + 0.5F);
        }
        for (std::uint32_t i = 0; i < p.segments; ++i) {
            const auto v0 = centre + 1 + i,
                       v1 = centre + 1 + (i + 1) % p.segments;
            if (ny > 0.F)
                tri(mesh, centre, v0, v1);
            else
                tri(mesh, centre, v1, v0);
        }
    };
    cap(h, 1.F, top_radius);
    cap(-h, -1.F, p.radius);
    return mesh;
}

PrimitiveMesh make_torus(const PrimitiveParams &p) {
    PrimitiveMesh mesh;
    for (std::uint32_t i = 0; i <= p.segments; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(p.segments);
        const float a = u * kTau;
        const float ca = std::cos(a), sa = std::sin(a);
        for (std::uint32_t j = 0; j <= p.rings; ++j) {
            const float v =
                static_cast<float>(j) / static_cast<float>(p.rings);
            const float b = v * kTau;
            const float cb = std::cos(b), sb = std::sin(b);
            const Vec3 n{ca * cb, sb, sa * cb};
            push(mesh,
                 {ca * (p.radius + p.minor_radius * cb), p.minor_radius * sb,
                  sa * (p.radius + p.minor_radius * cb)},
                 n, u, v);
        }
    }
    const auto stride = p.rings + 1;
    for (std::uint32_t i = 0; i < p.segments; ++i)
        for (std::uint32_t j = 0; j < p.rings; ++j) {
            const auto a = i * stride + j;
            quad(mesh, a, a + stride, a + stride + 1, a + 1);
        }
    return mesh;
}

} // namespace

const char *primitive_name(PrimitiveKind kind) {
    switch (kind) {
    case PrimitiveKind::plane:
        return "Plane";
    case PrimitiveKind::cube:
        return "Cube";
    case PrimitiveKind::circle:
        return "Circle";
    case PrimitiveKind::uv_sphere:
        return "UV Sphere";
    case PrimitiveKind::ico_sphere:
        return "Ico Sphere";
    case PrimitiveKind::cylinder:
        return "Cylinder";
    case PrimitiveKind::cone:
        return "Cone";
    case PrimitiveKind::torus:
        return "Torus";
    case PrimitiveKind::grid:
        return "Grid";
    default:
        return "Mesh";
    }
}

std::span<const PrimitiveField> primitive_fields(PrimitiveKind kind) {
    switch (kind) {
    case PrimitiveKind::plane:
        return kPlaneFields;
    case PrimitiveKind::cube:
        return kCubeFields;
    case PrimitiveKind::circle:
        return kCircleFields;
    case PrimitiveKind::uv_sphere:
        return kSphereFields;
    case PrimitiveKind::ico_sphere:
        return kIcoFields;
    case PrimitiveKind::cylinder:
        return kCylinderFields;
    case PrimitiveKind::cone:
        return kConeFields;
    case PrimitiveKind::torus:
        return kTorusFields;
    case PrimitiveKind::grid:
        return kGridFields;
    default:
        return {};
    }
}

PrimitiveParams primitive_defaults(PrimitiveKind kind) {
    PrimitiveParams p;
    switch (kind) {
    case PrimitiveKind::plane:
        p.size = 2.F;
        break;
    case PrimitiveKind::grid:
        p.size = 2.F;
        p.divisions = 10;
        break;
    case PrimitiveKind::cube:
        p.size = 1.F;
        break;
    case PrimitiveKind::circle:
        p.radius = 0.5F;
        p.segments = 32;
        break;
    case PrimitiveKind::uv_sphere:
        p.radius = 0.5F;
        p.segments = 32;
        p.rings = 16;
        break;
    case PrimitiveKind::ico_sphere:
        p.radius = 0.5F;
        p.subdivisions = 2;
        break;
    case PrimitiveKind::cylinder:
        p.radius = 0.4F;
        p.depth = 1.F;
        p.segments = 32;
        break;
    case PrimitiveKind::cone:
        p.radius = 0.4F;
        p.depth = 1.F;
        p.segments = 32;
        break;
    case PrimitiveKind::torus:
        p.radius = 0.5F;
        p.minor_radius = 0.15F;
        p.segments = 40;
        p.rings = 16;
        break;
    default:
        break;
    }
    return p;
}

void clamp_primitive_params(PrimitiveKind kind, PrimitiveParams &params) {
    for (const auto &field : primitive_fields(kind)) {
        if (field.real != nullptr) {
            auto &value = params.*(field.real);
            if (!std::isfinite(value))
                value = field.low;
            value = std::clamp(value, field.low, field.high);
        } else if (field.integer != nullptr) {
            auto &value = params.*(field.integer);
            value = std::clamp(value, static_cast<std::uint32_t>(field.low),
                               static_cast<std::uint32_t>(field.high));
        }
    }
}

PrimitiveMesh build_primitive(PrimitiveKind kind,
                              const PrimitiveParams &params) {
    PrimitiveParams p = params;
    clamp_primitive_params(kind, p);
    switch (kind) {
    case PrimitiveKind::plane:
        return make_plane(p);
    case PrimitiveKind::cube:
        return make_cube(p);
    case PrimitiveKind::circle:
        return make_circle(p);
    case PrimitiveKind::uv_sphere:
        return make_uv_sphere(p);
    case PrimitiveKind::ico_sphere:
        return make_ico_sphere(p);
    case PrimitiveKind::cylinder:
        return make_tube(p, p.radius);
    case PrimitiveKind::cone:
        return make_tube(p, 0.F);
    case PrimitiveKind::torus:
        return make_torus(p);
    case PrimitiveKind::grid:
        return make_grid(p);
    default:
        return {};
    }
}

} // namespace dcc
