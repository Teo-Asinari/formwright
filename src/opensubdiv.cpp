#include "dcc/opensubdiv.hpp"

#include <opensubdiv/far/primvarRefiner.h>
#include <opensubdiv/far/topologyRefinerFactory.h>
#include <opensubdiv/sdc/types.h>

#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace dcc {
namespace {
namespace Far = OpenSubdiv::Far;
namespace Sdc = OpenSubdiv::Sdc;

struct Position {
    float x{}, y{}, z{};
    void Clear() { x = y = z = 0.0F; }
    void AddWithWeight(const Position &source, float weight) {
        x += source.x * weight;
        y += source.y * weight;
        z += source.z * weight;
    }
};

Vec3 subtract(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
void add(Vec3 &a, Vec3 b) {
    a.x += b.x;
    a.y += b.y;
    a.z += b.z;
}

void calculate_normals(Mesh &mesh) {
    for (auto &vertex : mesh.vertices)
        vertex.normal = {};
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        auto &a = mesh.vertices[mesh.indices[i]];
        auto &b = mesh.vertices[mesh.indices[i + 1]];
        auto &c = mesh.vertices[mesh.indices[i + 2]];
        const auto normal = cross(subtract(b.position, a.position),
                                  subtract(c.position, a.position));
        add(a.normal, normal);
        add(b.normal, normal);
        add(c.normal, normal);
    }
    for (auto &vertex : mesh.vertices) {
        const auto length = std::sqrt(vertex.normal.x * vertex.normal.x +
                                      vertex.normal.y * vertex.normal.y +
                                      vertex.normal.z * vertex.normal.z);
        if (length > 0.0F) {
            vertex.normal.x /= length;
            vertex.normal.y /= length;
            vertex.normal.z /= length;
        }
    }
}
} // namespace

Mesh subdivide_catmull_clark(const Mesh &mesh, std::uint32_t level) {
    if (level == 0 || level > 6)
        throw std::invalid_argument("subdivision level must be in [1, 6]");
    if (mesh.vertices.empty() || mesh.indices.empty() ||
        mesh.indices.size() % 3 != 0)
        throw std::invalid_argument(
            "subdivision requires a non-empty triangle mesh");
    if (mesh.vertices.size() >
            static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        mesh.indices.size() >
            static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::invalid_argument(
            "mesh is too large for OpenSubdiv topology indices");

    std::vector<int> face_sizes(mesh.indices.size() / 3, 3);
    std::vector<int> indices;
    indices.reserve(mesh.indices.size());
    for (const auto index : mesh.indices) {
        if (index >= mesh.vertices.size())
            throw std::invalid_argument("mesh index is out of range");
        if (index >
            static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
            throw std::invalid_argument("mesh index exceeds OpenSubdiv range");
        indices.push_back(static_cast<int>(index));
    }

    Far::TopologyDescriptor descriptor;
    descriptor.numVertices = static_cast<int>(mesh.vertices.size());
    descriptor.numFaces = static_cast<int>(face_sizes.size());
    descriptor.numVertsPerFace = face_sizes.data();
    descriptor.vertIndicesPerFace = indices.data();
    Far::TopologyRefinerFactory<Far::TopologyDescriptor>::Options options(
        Sdc::SCHEME_CATMARK);
    std::unique_ptr<Far::TopologyRefiner> refiner(
        Far::TopologyRefinerFactory<Far::TopologyDescriptor>::Create(
            descriptor, options));
    if (!refiner)
        throw std::runtime_error("OpenSubdiv rejected mesh topology");
    Far::TopologyRefiner::UniformOptions uniform(static_cast<int>(level));
    uniform.fullTopologyInLastLevel = true;
    refiner->RefineUniform(uniform);

    std::vector<Position> source;
    source.reserve(mesh.vertices.size());
    for (const auto &vertex : mesh.vertices)
        source.push_back(
            {vertex.position.x, vertex.position.y, vertex.position.z});
    Far::PrimvarRefiner primvars(*refiner);
    for (int current = 1; current <= static_cast<int>(level); ++current) {
        std::vector<Position> destination(static_cast<std::size_t>(
            refiner->GetLevel(current).GetNumVertices()));
        primvars.Interpolate(current, source.data(), destination.data());
        source = std::move(destination);
    }

    Mesh result{mesh.id, mesh.name};
    result.vertices.reserve(source.size());
    for (const auto &position : source)
        result.vertices.push_back({{position.x, position.y, position.z}, {}});
    const auto &topology = refiner->GetLevel(static_cast<int>(level));
    for (int face = 0; face < topology.GetNumFaces(); ++face) {
        const auto vertices = topology.GetFaceVertices(face);
        for (int corner = 1; corner + 1 < vertices.size(); ++corner) {
            result.indices.push_back(static_cast<std::uint32_t>(vertices[0]));
            result.indices.push_back(
                static_cast<std::uint32_t>(vertices[corner]));
            result.indices.push_back(
                static_cast<std::uint32_t>(vertices[corner + 1]));
        }
    }
    calculate_normals(result);
    return result;
}

} // namespace dcc
